#pragma once

#include <memory>

#include <QHash>
#include <QString>
#include <QStringList>

#include "doc/Document.h"

namespace viki {

// Result of the native (in-tree) DWG reader. It fills `document` directly from
// the DWG object stream — no DXF is written, no converter process is started.
struct DwgNativeResult {
    bool ok = false;
    // The file carries a DWG generation this reader does not decode (R13/R14,
    // R2004+, R2007+). The caller must fall through to the historic chain
    // (libdxfrw, then LibreDWG's dwg2dxf); this is not an error by itself.
    bool unsupported = false;
    QString error;              // actionable sentence when ok == false
    QString detail;             // raw diagnosis behind a refusal
    int imported = 0;           // entities placed in the document
    int skipped = 0;            // objects/entities named but not mapped
    QStringList skippedTypes;   // unique names (DWG vocabulary: SPLINE, VIEWPORT…)
    // Per-type counts for every type the reader actually mapped, so a palier
    // can be judged type by type against a reference (docs/DWG_NATIF.md §5).
    QHash<QString, int> typeCounts;
    // Same, for the types that were named and left out (counted, never silent).
    QHash<QString, int> skippedCounts;
    std::unique_ptr<Document> document;
};

// The six-byte DWG signature of `path` ("AC1015"), empty when the file does not
// start with a DWG signature. Cheap: reads 6 bytes.
QString dwgNativeVersion(const QString& path);

// True when `path` is a DWG this reader decodes natively. Today: AC1015
// (R2000) only — the format vikiCAD itself writes, docs/DWG_NATIF.md §4.
bool dwgNativeHandles(const QString& path);

// Reads an R2000 (AC1015) DWG into a fresh Document: header, CLASSES, the
// object map, then the bit-packed objects. Unsupported object types are named
// and counted, never dropped silently. Geometry is taken in drawing units
// (millimetres for the corpus; $INSUNITS is not decoded yet, see the DEVLOG).
// Returns ok == false with `unsupported == true` for any other DWG generation.
DwgNativeResult importDwgNative(const QString& path);

} // namespace viki
