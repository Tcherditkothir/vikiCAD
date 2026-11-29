#pragma once

#include <memory>

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// S4 — READ A KiCad SCHEMATIC, FOR CONSULTATION ONLY.
//
// `.kicad_sch` is a plain s-expression file, and KiCad 6+ made it the project
// format. Reading it is the cheap half of interoperability: a KiCad user can
// hand us a sheet, we draw it, netlist it and plot it — and we never write it
// back. Writing somebody else's format is how you produce a file their tool
// opens "a bit wrong"; that decision was taken once for `.SchDoc` (S1) and it
// holds here.
//
// What is read: lib_symbols (rectangle / polyline / circle / arc / pin),
// symbol instances with their Reference / Value / Footprint properties and
// pins transformed through the instance placement, wires, buses, junctions,
// net labels, global labels, hierarchical labels, free texts, sheets and their
// sheet pins.
//
// What is not: ERC markers, image records, colours beyond black-on-white, and
// multi-unit symbols beyond the unit-1 geometry (warned, never silent).
//
// COORDINATES. KiCad draws with Y DOWN in millimetres; vikiCAD draws with Y UP.
// Every point is written as (x, -y) so the sheet comes in right side up, and a
// pin's electrical end is the file's own `(at x y)` — the tip, not the body
// end, which is what the netlist joins on.
namespace viki {

struct KicadSchImportResult {
    bool ok = false;
    QString error;
    int entities = 0;
    int symbols = 0;
    int pins = 0;
    int wires = 0;
    int junctions = 0;
    int labels = 0;
    int texts = 0;
    int sheets = 0;
    int skipped = 0;
    QStringList skippedTypes;
    QStringList warnings;
    QString title;
    QString paper;
    std::unique_ptr<Document> document;
};

// Cheap content sniff: the file starts with `(kicad_sch` after whitespace.
bool looksLikeKicadSch(const QString& path);

KicadSchImportResult importKicadSch(const QString& path);

} // namespace viki
