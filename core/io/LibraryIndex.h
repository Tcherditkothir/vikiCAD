#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <vector>

#include "pcb/FootprintLib.h"
#include "sch/SymbolLib.h"

// LIB-13 — THE LIBRARY BROWSER'S MODEL (the headless half of the GUI panel).
//
// The panel renders this object and NOTHING else: the two library scanners
// (sch::scanSymbolLibrary, pcb::scanFootprintLibrary) are the sources of truth,
// and the index is a pure, immutable snapshot built from them. No document, no
// widget and no command processor is touched here, so the counting, the
// incremental search and the trio resolution are provable by Catch2 alone.
//
// THE TRIO is resolved by CANONICAL NAME, the same rule the library index and
// the SYMBLIB/FOOTLIB commands use: a symbol's `footprint` field names a
// footprint of that name, a footprint's `symbol`/`model3d` fields name the
// other two legs. A missing leg is NAMED, never invented — the panel says
// "missing footprint 'X'" instead of showing a blank trio.
namespace viki {
namespace io {

enum class LibraryKind { Symbol, Footprint, Model3d };

QString libraryKindName(LibraryKind kind);

// One row of the tree: the kind and the canonical name are the identity.
struct LibraryRow {
    LibraryKind kind = LibraryKind::Symbol;
    QString name;
    QString description;
    QString prefix;
    QString value;       // symbol default value
    int pins = 0;        // symbol pin count (from SYMBLIB's reader)
    int pads = 0;        // footprint pad count
    double heightMm = 0.0;
    QString footprint;   // symbol -> footprint, by name
    QString symbol;      // footprint -> symbol, by name
    QString model3d;     // footprint -> model, by name
    bool modelPresent = false; // the referenced STEP file is on disk
};

// One leg of the resolved trio for a selected row. `present` says the leg was
// FOUND in the libraries (or, for a model, that its file exists); a missing
// leg still carries the name it was looking for.
struct TrioLeg {
    LibraryKind kind = LibraryKind::Symbol;
    QString name;
    bool present = false;
    QString detail;
};

struct Trio {
    QString selectedKind;
    QString selectedName;
    QVector<TrioLeg> legs;
    QStringList missing; // named reasons, empty when every leg is fully present
    // `complete` says the three LEGS are named and the two library links
    // (symbol <-> footprint) resolve. A named 3D model whose STEP file is not
    // installed is still a resolved LEG; its file absence is reported in
    // `missing` ("file missing") but does not make the LINK incomplete — the
    // shipped share/ has two such models and that is a normal state.
    bool complete() const { return legs.size() == 3 && legs[0].present && legs[1].present
                                   && !legs[2].name.isEmpty(); }
};

// The snapshot. `roots` are the actual search directories the scanners used,
// quoted in `stateJson()` so a proof can see WHERE the 5+2 entries came from.
struct LibraryIndexModel {
    QVector<LibraryRow> symbols;    // sorted by name
    QVector<LibraryRow> footprints; // sorted by name
    QStringList symbolRoots;
    QStringList footprintRoots;
    QStringList warnings;

    int count() const { return symbols.size() + footprints.size(); }

    // Incremental, case-insensitive substring search over name, description,
    // prefix and value. Empty text keeps every row. The ORDER of the source is
    // preserved, so the tree does not shuffle as the user types.
    QVector<LibraryRow> filtered(const QString& text) const;

    // Resolve the trio of a row. `kindName`/`name` are the row's identity (the
    // names `query ui` publishes). A symbol resolves its footprint by the
    // symbol's link; a footprint resolves its symbol and its 3D model; a model
    // row is currently only reachable through a footprint. A name with no
    // counterpart yields a NAMED missing reason.
    Trio trio(const QString& kindName, const QString& name) const;

    QJsonObject stateJson(const QString& filter, const QString& selectedKind,
                          const QString& selectedName) const;
};

// Scan the two libraries and build the snapshot. The scanners are called ONCE
// here; a caller that has already scanned may build from `buildLibraryIndex`.
LibraryIndexModel scanLibraryIndex();
// Build from already-scanned libraries (tests pass hand-made libraries here,
// so counting/search/trio are tested without touching share/).
LibraryIndexModel buildLibraryIndex(const sch::SymbolLibrary& syms,
                                    const pcb::FootprintLibrary& fps);

} // namespace io
} // namespace viki
