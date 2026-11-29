#pragma once

#include <memory>

#include <QString>
#include <QStringList>

#include "doc/Document.h"

namespace viki {

// Result of reading an Altium Designer schematic (.SchDoc).
struct SchDocImportResult {
    bool ok = false;
    QString error;
    int records = 0;       // property records decoded from the FileHeader stream
    int entities = 0;     // entities added to the document
    int skipped = 0;      // records of a kind the importer does not draw
    QStringList skippedTypes;
    QStringList warnings;
    int components = 0;   // RECORD=1 count (for the status line)
    int pins = 0;         // RECORD=2 count
    int sheetSymbols = 0; // RECORD=15: child sheets referenced, drawn as boxes
    QString sheetSize;    // "A3 1550x1110" style, from SHEETSTYLE/CUSTOMX
    QStringList layers;
    std::unique_ptr<Document> document;
};

// True when the file is an OLE2 compound document carrying a FileHeader stream
// whose first record is an Altium schematic header.
bool looksLikeSchDoc(const QString& path);

// Imports an Altium Designer schematic into a fresh Document, viewing-grade:
// the drawing is reproduced faithfully (wires, symbol primitives, pins, texts,
// ports, junctions, power ports, sheet symbols, page frame) in millimetres, on
// five named layers. Electrical connectivity is NOT built here — the geometry
// carries what a net builder needs (a pin's electrical end is
// LOCATION + orientation * PINLENGTH), but no net objects are created.
// Filled rectangles/polygons keep their fill; images and the title-block text
// are skipped with warnings.
SchDocImportResult importSchDoc(const QString& path);

} // namespace viki
