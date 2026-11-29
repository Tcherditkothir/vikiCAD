#pragma once

#include <memory>
#include <vector>

#include <QString>
#include <QStringList>

#include "doc/Document.h"
#include "sch/Netlist.h"

// S3.4 — MULTI-SHEET RESOLUTION.
//
// A project is a root sheet plus the sheets its sheet symbols point to. On the
// drawing this is what S1 already imports from Altium:
//
//   * a SHEET SYMBOL (a box on the parent) names a child FILE and a sheet name;
//   * SHEET ENTRIES ride on that box's edge, one per signal, each with a name
//     and a connection point where the parent's wire attaches;
//   * inside the child sheet, a HIERARCHICAL PORT with the same name is the
//     other end of that signal.
//
// The netlist is built by translating every sheet INSTANCE far apart (so no two
// sheets can touch by accident), giving each hierarchical entry and the child
// port it names the SAME scoped join key, and then running the ordinary
// union-find over the whole project (sch/Netlist::netlistFromSet). One rule, one
// builder: a project and a flat sheet are read by the same code.
//
// Naming, as the card requires:
//   * net labels join across sheets by name (project-global), and a label that
//     actually lands on more than one sheet is REPORTED — joined, but never
//     silently;
//   * power ports join globally by name;
//   * a hierarchical port joins ONLY its own parent's sheet entry: two
//     instances of the same child sheet never meet through a port name;
//   * a port with no matching entry, an entry with no matching port, and a
//     dangling port or entry are each reported BY NAME AND BY SHEET.
namespace viki {
namespace sch {

struct SheetInstance {
    QString path;  // "" for the root, else the symbol chain ("PSU", "PSU/LDO")
    QString label; // display label used in the netlist: "root/PSU/LDO"
    QString name;  // SHEETNAME of the symbol (or the file's base name)
    QString file;  // file the instance was read from (absolute); "" for the root
    int depth = 0;
};

struct SheetSymbolRef {
    EntityId entity = kInvalidEntityId;
    QString file;  // sch.sheetfile as written on the sheet
    QString name;  // sch.sheetname
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
    QStringList entries; // names of the sheet entries riding on this box
};

struct ProjectSheets {
    bool ok = false;      // false only when the root itself cannot be read
    QString error;
    Netlist netlist;      // the project netlist (flat when there is no symbol)
    std::vector<SheetInstance> instances;
    QStringList warnings; // hierarchy problems, in the order they were found
};

// Resolves the sheet tree rooted at `root` and returns the PROJECT netlist.
// Child files are read through the same dispatch as File>Open (io/FileOpen), so
// a child may be a .vkd as well as an imported .SchDoc. Relative sheet file
// names resolve against the root document's directory; without a directory the
// hierarchy is NOT resolved and says so.
ProjectSheets buildProjectNetlist(const Document& root);

// The sheet symbols of `doc` with the entries riding on each (read from the
// `sch.*` tags; geometry from the box stroke). Used by the commands to report
// what a sheet is made of.
std::vector<SheetSymbolRef> sheetSymbols(const Document& doc);

// The scoped join key of a hierarchical link: one per (sheet instance, symbol,
// entry name). Exposed for the editor so a placed entry and a placed port in
// the child sheet agree on the same spelling.
QString hierarchyKey(const QString& instancePath, int symbolIndex, const QString& name);

// ---------------------------------------------------------------- construction
// The two objects a parent sheet needs in order to have children at all. Both
// work on the plain document (socle A): a sheet symbol is a box carrying
// `sch.sheetfile`/`sch.sheetname`, a sheet entry is a glyph on that box's border
// carrying its name and its connection point.
struct SheetObjectResult {
    bool ok = false;
    QString error;
    EntityId id = kInvalidEntityId;
    QStringList notes;
};

// SHEET — a sheet symbol naming `file`, `w` x `h` mm at `at` (bottom-left).
SheetObjectResult addSheetSymbol(Document& doc, const QString& file, const QString& name,
                                  const Vec2d& at, double w, double h);

// SHEETENTRY — a named entry snapped onto the border of the sheet symbol that
// contains `at`; the connection point is the border point, so the parent's wire
// attaches there. Fails, naming what is there, when no symbol holds `at`.
SheetObjectResult addSheetEntry(Document& doc, const QString& name, const Vec2d& at);

} // namespace sch
} // namespace viki
