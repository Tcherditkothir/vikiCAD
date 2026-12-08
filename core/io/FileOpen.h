#pragma once

#include <memory>

#include <QString>
#include <QStringList>

#include "doc/Document.h"
#include "solid/SolidEntity.h"

namespace viki {

// "Open any file" — the File>Open dispatch by extension, shared by the GUI
// (via its own loadFile wrapper) and the offline CLI `open` verb (issue #11:
// `open FILE.stl` used to fail with "not a VikiCAD file" while `import` and
// the GUI accepted the same file — one dispatch for every channel).
//
// Recognition order, exactly the GUI's:
//   directory              -> Gerber kit (one layer per fab file)
//   .vkd                   -> the native SQLite store
//   .dxf / .dwg            -> LibreDXF/LibreDWG importers (when built with DXF)
//   .step / .stp           -> STEP via XCAF (colours, names, notes sidecar)
//   .igs / .iges           -> IGES via the same XCAF pipeline (surfaces)
//   .stl                   -> mesh import (one mesh-backed solid)
//   .brd / .sch / .lbr     -> EAGLE 6+ XML (content-sniffed for older files)
//   .pcbdoc                -> Altium Designer board (OLE2, per-type storages)
//   .schdoc                -> Altium Designer schematic (OLE2, text records)
//   lone fab file          -> Gerber/Excellon CONTENT sniff, one-file kit
//   anything else          -> native-store fallback: the historical CLI open
//                             read .vkd content whatever the extension, and
//                             that never breaks (renamed/extensionless files).
//
// Import paths tag components the way File>Open does (STEP/IGES: file name
// only where the file carried none; STL: always) so assembly trees and
// exports read the same whichever channel opened the file.

struct OpenFileResult {
    bool ok = false;
    QString error;      // set only when ok is false (actionable, see docs/DWG.md)
    QString detail;     // raw importer/converter log behind a refusal (CLI `error.detail`)
    QString kind;       // "vkd" "dxf" "dwg" "step" "iges" "stl" "eagle" "schdoc"
                        // "pcbdoc" "gerberkit"
    QStringList messages; // File>Open parity lines (import summary, warnings)

    std::unique_ptr<Document> document; // null on failure

    // Per-kind counters, mirroring the CLI `import` JSON so a caller can read
    // the same numbers from either verb:
    int solids = 0;       // step/iges/stl
    int triangles = 0;    // stl
    int imported = 0;     // dxf/dwg/eagle
    int skipped = 0;      // dxf/dwg/eagle
    int sheets = 0;       // eagle schematics (>1 = side-by-side sheets)
    int components = 0;   // schdoc: components, pins, child-sheet symbols
    int pins = 0;         // schdoc
    int sheetSymbols = 0; // schdoc
    int pads = 0;         // pcbdoc: pads read (their nets are NETLIST PCB's job)
    QString sheetSize;    // schdoc: page frame size in mm
    int notes = 0;        // step sidecar notes
    int colored = 0;      // step: what the FILE carried (0 = no colour in file)
    int named = 0;        // step: solids with a part name from the file
    int files = 0;        // gerberkit: files imported
    int entities = 0;     // gerberkit: entities created
    QString eagleKind;    // eagle: "board" | "schematic"
    QStringList layers;       // dxf/dwg/eagle/gerberkit
    QStringList skippedTypes; // dxf/dwg/eagle
    QStringList warnings;     // stl/gerberkit (issue #4 advisories, kit noise)
    QStringList skippedFiles; // gerberkit: "<file>: <reason>"
    // dxf/dwg: what read the file and how long it took — the route's answer
    // ("native" | "libdxfrw" | "dwg2dxf", dwgVersion = "AC1027 (2013)").
    // Published as fields by the CLI `open` reply and on the summary line.
    QString reader;
    QString dwgVersion;
    qint64 elapsedMs = 0;

    // True when the file came in through an importer rather than the native
    // store. Callers use it to decide whether `--save` (which would overwrite
    // the SOURCE file with a .vkd payload) makes sense at all.
    bool importedKind() const { return !kind.isEmpty() && kind != QLatin1String("vkd"); }
};

OpenFileResult openFileAny(const QString& path);

// A MULTI-FILE selection, one layer per file: the File>Open dialog with several
// files picked, `open A.GTL B.GBL`, a desktop "Open with" on a selection. Every
// member must sniff as Gerber RS-274X or Excellon (a directory is expanded by
// the kit importer); a non-fab member is refused BY NAME rather than silently
// dropped. Paint order and the outline election are computed across the whole
// selection, and the import is ONE transaction (a single undo).
OpenFileResult openFileAny(const QStringList& paths);

} // namespace viki
