#pragma once

#include <memory>

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include "doc/Document.h"

namespace viki {

struct DxfImportResult {
    bool ok = false;
    // Actionable sentence for the user: what could not be read and what to do
    // about it (docs/DWG_NATIF.md). Never a raw converter log — that lives in
    // detail.
    QString error;
    // Raw converter/library log behind a refusal (LibreDWG's own dump). Published
    // as the CLI's `error.detail` field so the noise is available without
    // becoming the message.
    QString detail;
    int imported = 0;                 // entities converted
    int skipped = 0;                  // entities of unsupported types
    QStringList skippedTypes;         // unique type names skipped
    // Per-type entity counts, filled by the native DWG reader so a palier can
    // be judged type by type against a reference (docs/DWG_NATIF.md §5). Empty
    // for the DXF and libdxfrw paths, which do not count per type.
    QHash<QString, int> typeCounts;
    // The importer's own report (see DwgNativeResult::report): the container,
    // the object map and every object left out by name. Persisted in the .vkd
    // under `import_report`, so `query --describe` still answers
    // `unknownObjects` long after the source file is gone.
    QJsonObject importReport;
    // What actually read the file, published by every channel so a success
    // names its reader instead of leaving it to be inferred:
    // "AC1027 (2013)", and "native" | "libdxfrw" | "dwg2dxf". Both empty for a
    // plain DXF source.
    QString dwgVersion;
    QString reader;
    // Wall time of the whole import (native read, or the converter chain).
    qint64 elapsedMs = 0;
    std::unique_ptr<Document> document;
};

// Imports a DXF file (R12..2018, ASCII or binary) into a fresh Document.
// Model space only; unsupported entity types are counted, not fatal.
DxfImportResult importDxf(const QString& path);

// Imports a DWG file through the ONE route decision (core/io/DwgRoute.h): the
// in-tree reader for the generations it decodes, the historic chain (libdxfrw,
// then GNU LibreDWG's dwg2dxf) for the others. A DWG neither reader can make
// sense of — or one past the reader's memory budget — is REFUSED with a named
// cause and a remedy, in bounded time and memory. See docs/DWG_NATIF.md.
DxfImportResult importDwg(const QString& path);

// The one success line every channel shows (CLI `open`/`import` messages, GUI
// command bar and status bar, and the plugin through the CLI): counters plus
// the reader that produced them ("AC1027 (2013) read by the native reader") and
// the types left out by name. There is exactly one copy of this sentence
// (docs/LESSONS.md: duplicated report builders drift).
QString dxfImportSummary(const DxfImportResult& result, const QString& path);

// The DWG generation declared by the file's 6-byte signature, for the refusal
// message: "AC1027 (2013)". Empty when the file does not carry a DWG signature.
QString dwgFormatLabel(const QString& path);

// One actionable cause out of a converter/library log dump: its first ERROR
// line, else its first Warning, stripped of the prefix and capped. Empty when
// the log carries nothing usable.
QString dwgCauseLine(const QString& rawLog);

// The refusal a user can act on. `formatLabel` and `cause` may be empty.
// Names the reader that refused and says how to get the drawing in: first a
// DXF re-export (or a neighbouring .dxf when one exists), then a newer
// LibreDWG. Exposed for tests.
QString dwgUnreadableMessage(const QString& formatLabel, const QString& cause,
                             const QString& sourcePath = QString());

// Decodes MTEXT inline formatting to plain text: \P -> newline, group braces
// and {\f...;}/ \H/ \W/ \C/... runs stripped, \S stacks -> "a/b", \U+XXXX and
// %%-symbols resolved. Exposed for tests.
QString decodeMtextContent(const QString& raw);

// Decodes TEXT %%-symbols: %%d -> degree, %%c -> diameter, %%p -> plus/minus,
// %%u/%%o style toggles dropped, %%% -> '%'.
QString decodeTextSymbols(const QString& raw);

} // namespace viki
