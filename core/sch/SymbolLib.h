#pragma once

#include <memory>
#include <vector>

#include <QString>
#include <QStringList>

#include "doc/Document.h"
#include "geom/Vec2d.h"

// Symbol library for schematic documents (S3.1, option A — native light model).
//
// A symbol is NOT a second kind of block: it is an ordinary BlockDef stored in a
// `.vkd` of the library folder. Its pins are ordinary entities of that block —
// a PolylineEntity per pin, drawn from the pin LOCATION (the body end) to the
// electrical tip, carrying its own data in extra():
//
//   sch.role       "pin"                                  (what the netlist reads)
//   sch.pinnumber  "1" / "A3" / "GND"
//   sch.pinname    "VIN"                                  (may be empty)
//   sch.elec       "input|output|bidir|tristate|passive|power"
//   sch.pindir     direction in degrees, 0 = +X           (block coordinates)
//   sch.pinlen     length in mm
//
// The electrical tip is therefore `location + direction × length` — the rule
// measured on the reference sheets in S1 (122 of 172 Altium pin tips land on a
// wire vertex, 0 on the pin's LOCATION). Nothing about a pin is a drawing
// convention: it is data of the block, and a rotation/mirror moves it with the
// insert transform.
//
// DESIGNATOR / VALUE / FOOTPRINT are AttDefEntity entries of the block, filled
// by SymbolPlacement::designator/value when the symbol is inserted (the INSERT
// mechanism that already existed; no new attribute model).
//
// Library layout: a directory of `.vkd` files + an `index.json` naming each
// symbol's file, description, prefix and default value. The index is metadata
// and an accelerator; the `.vkd` stays the truth for geometry and pins.
namespace viki {
namespace sch {

// Electrical role of a pin, as carried by `sch.elec`. `tristate` is spelled
// "tri-state" in Altium exports; both spellings are accepted on read.
//
// The list is EIGHT values, not six: open collector and open emitter exist in
// Altium (`ELECTRICAL` 3 and 6) and in KiCad (`open_collector`,
// `open_emitter`), and the reference corpus carries 7 open-collector pins. A
// six-value vocabulary would have to collapse them into "output" and the round
// trip could no longer give back the type it was handed (LIB-4b).
enum class PinRole { Input, Output, Bidir, TriState, Passive, Power, OpenCollector, OpenEmitter };

QString pinRoleName(PinRole role);                       // "bidir", "tristate"
bool pinRoleFromName(const QString& name, PinRole* out); // accepts "tri-state"

struct SymbolPin {
    QString number;
    QString name;
    PinRole role = PinRole::Passive;
    Vec2d location;          // block coordinates: the body end (Altium LOCATION)
    double direction = 0.0;  // degrees, 0 = +X, positive = CCW
    double length = 0.0;     // mm

    // The electrical end: location + direction × length.
    Vec2d tip() const;
};

// One entry of the library index (one symbol).
struct SymbolEntry {
    QString name;        // block name, the token SYMBOL takes
    QString file;        // absolute path of the .vkd holding the block
    QString description; // human line for SYMBLIB
    QString prefix = QStringLiteral("U"); // default designator prefix
    QString value;       // default value shown on insert
    QStringList tags;    // free labels ("power", "connector", ...)
    // THE TRIO LINK: the footprint this symbol belongs with, BY CANONICAL NAME
    // — the name the footprint library answers to (pcb/FootprintLib.h), never a
    // path. It comes from the symbol block's FOOTPRINT AttDef (the same field
    // an Altium `.SchLib` states through RECORD=45 MODELTYPE=PCBLIB, and a
    // KiCad `.kicad_sym` through its "Footprint" property), so the `.vkd`
    // stays the source of truth and `SYMBLIB JSON` can publish the trio.
    QString footprint;
};

struct SymbolLibrary {
    QStringList roots;                // searched directories, in order
    std::vector<SymbolEntry> entries; // sorted by name
    QStringList warnings;            // unreadable index/file, duplicate names
};

// The directories searched for symbols, in order:
//   1. $VIKICAD_SYMBOLS (colon-separated) when set — tests and users use this;
//   2. <application dir>/../share/vikicad/symbols and share/symbols beside the
//      build tree (install layout and build layout);
//   3. the directory compiled in (VIKICAD_SYMBOL_DIR, the shipped library);
//   4. $XDG_DATA_HOME/vikicad/symbols (a per-user library, may be absent).
QStringList symbolRoots();

// Scans `roots` (default: symbolRoots()). Reads each index.json when present,
// then falls back to scanning *.vkd for symbols the index does not name.
SymbolLibrary scanSymbolLibrary(const QStringList& roots = QStringList());
const SymbolEntry* findSymbol(const SymbolLibrary& lib, const QString& name);

// A symbol read out of the library: the block definition (kept alive by
// `document`) plus its pins in block coordinates.
struct SymbolDefinition {
    bool ok = false;
    QString error;
    SymbolEntry entry;
    Vec2d basePoint;
    std::vector<SymbolPin> pins;
    std::unique_ptr<Document> document; // holds the BlockDef named entry.name
};

SymbolDefinition loadSymbol(const SymbolEntry& entry);

// Reads the pin data out of an already-loaded block definition (used by the
// loader and by tests; returns the pins in block coordinates).
std::vector<SymbolPin> readBlockPins(const BlockDef& def);

struct SymbolPlacement {
    QString name;               // library symbol name
    Vec2d position;             // insertion point of the block base
    double rotationDeg = 0.0;   // CCW degrees
    QString mirror;             // "" | "X" | "Y" | "BOTH" ("" = none)
    QString designator;         // empty = auto (prefix + next free number)
    QString value;              // empty = the library default
};

struct SymbolInsertResult {
    bool ok = false;
    QString error;
    EntityId insertId = kInvalidEntityId;
    QString designator;
    QString value;
    QString blockName;
    std::vector<SymbolPin> pins; // ABSOLUTE coordinates (post rotation/mirror)
};

// Inserts `pl` into `doc`. Opens its own transaction when none is open (so the
// GUI command line, the IPC and the CLI share one code path) and copies the
// library block definition into the document the first time it is used.
SymbolInsertResult insertSymbol(Document& doc, const SymbolPlacement& pl);

// Next free designator for `prefix` ("R" → "R7") by scanning the INSERT
// attributes already in `doc`. Placeholder until F3 (annotation) lands.
QString nextDesignator(const Document& doc, const QString& prefix);

// The insert transform of `pl` for a block whose base point is `base`:
// T(position) · R(rotation) · S(mirror) · T(-base).
Xform2d placementXform(const SymbolPlacement& pl, const Vec2d& base);

// Text views: SYMBLIB (list) and SYMBLIB <name> (one symbol, pins included).
QString symbolListText(const SymbolLibrary& lib);
QString symbolInfoText(const SymbolDefinition& def);

} // namespace sch
} // namespace viki
