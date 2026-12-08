#pragma once

#include <memory>

#include <QHash>
#include <QJsonObject>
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
    // The refusal is FINAL: the caller must not hand the file to the converter
    // chain either (past the reader's memory budget — the chain would cost
    // more, not less). Distinct from `unsupported`, which invites the chain.
    bool fatal = false;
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
    // The import report as the product publishes it (`unknownObjects` by
    // `query --describe` and by DESCRIBE): the container that was read, the
    // object map size, the per-type mapped counts, and every object left out
    // with its DWG name and population. Filled even when ok == false.
    QJsonObject report;
    // Wall time of the whole read (open + container + objects), published by
    // the report and by the import messages so a corpus table never has to be
    // rebuilt from `time` wrappers alone.
    qint64 elapsedMs = 0;
    std::unique_ptr<Document> document;
};

// The six-byte DWG signature of `path` ("AC1015"), empty when the file does not
// start with a DWG signature. Cheap: reads 6 bytes.
QString dwgNativeVersion(const QString& path);

// True when `path` is a DWG this reader decodes natively: R2000 (AC1015, palier
// P1), the sectioned container with the 2010+ object header — R2010 (AC1024),
// R2013 (AC1027) and R2018 (AC1032), palier P2 — and the Reed-Solomon paged
// container of R2007 (AC1021-AC1023), palier P3 (docs/DWG_NATIF.md §5).
// R2004 (AC1018) shares the container but has neither the R2007 nor the 2010
// object header and no test file here: it is refused by name.
bool dwgNativeHandles(const QString& path);

// Reads a DWG into a fresh Document: header, CLASSES, the object map, then the
// bit-packed objects. For the R2004 container (palier P2) the compressed pages
// are read one at a time from the file and the named section is decompressed
// once; every data page's Adler-32 is verified. For the R2007 container (palier
// P3) each system page is a (255,239) Reed-Solomon code word and each data page
// a (255,251) one, decoded and repaired before use, and the repairs are
// published. Unsupported object types are named and counted with their
// population, never dropped silently; the same accounting is published as
// `report` (queryjson `unknownObjects`). Geometry is taken in drawing units
// (millimetres for the corpus; $INSUNITS is not decoded yet, see the DEVLOG).
// Returns ok == false with `unsupported == true` for any other DWG generation.
DwgNativeResult importDwgNative(const QString& path);

} // namespace viki
