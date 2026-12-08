#include "FileOpen.h"

#include <QFileInfo>

#include "doc/EntitiesEx.h"
#include "pcb/CrossSelect.h"

#ifdef VIKICAD_HAS_DXF
#include "io/DxfImporter.h"
#endif
#include "io/EagleImporter.h"
#include "io/GerberKit.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "io/KicadSchIo.h"
#include "io/SchDocIo.h"
#include "io/StepIo.h"
#include "io/StlIo.h"

namespace viki {

namespace {

// STEP/IGES File>Open parity: the file name tags solids only where the file
// carried no part name of its own — overwriting would throw away what XCAF
// just recovered. (Copied from MainWindow::loadFile; keep the two in step.)
void tagUnnamedSolids(Document& doc, const QString& path)
{
    const QString comp = QFileInfo(path).completeBaseName();
    for (const EntityId id : doc.drawOrder())
        if (auto* s = dynamic_cast<SolidEntity*>(doc.entity(id)))
            if (s->component.isEmpty())
                s->component = comp;
}

// Fills the OpenFileResult kit fields + the File>Open parity lines shared by
// every channel (GUI command bar, CLI `open`, CLI `import`). `label` names the
// source: the directory/file path, or "N selected file(s)".
void fillKitResult(OpenFileResult& r, const GerberKitResult& k, const QString& label)
{
    r.kind = QStringLiteral("gerberkit");
    r.files = int(k.files.size());
    r.entities = k.entities;
    r.layers = k.layers;
    r.skippedFiles = k.skipped;
    r.warnings = k.warnings;
    r.messages.append(
        QStringLiteral("Gerber kit: %1 file(s) -> %2 layer(s), %3 entities from %4")
            .arg(k.files.size())
            .arg(k.layers.size())
            .arg(k.entities)
            .arg(label));
    if (!k.skipped.isEmpty())
        r.messages.append(
            QStringLiteral("  skipped: %1").arg(k.skipped.join(QStringLiteral("; "))));
    if (!k.warnings.isEmpty())
        r.messages.append(QStringLiteral("  %1 warning(s), first: %2")
                              .arg(k.warnings.size())
                              .arg(k.warnings.first()));
}

} // namespace

// The dispatch itself. Both overloads below finish through adoptOpened().
namespace {

OpenFileResult openFileAnyRaw(const QString& path)
{
    OpenFileResult r;
    const QFileInfo info(path);
    const auto ends = [&path](const char* ext) {
        return path.endsWith(QLatin1String(ext), Qt::CaseInsensitive);
    };

    // A directory is a Gerber kit (fab outputs, one layer per file) — the
    // same content-sniffed importer File>Open uses.
    if (info.isDir()) {
        r.document = std::make_unique<Document>();
        const GerberKitResult k = importGerberKit(*r.document, path);
        if (!k.ok) {
            r.error = k.error;
            return r;
        }
        fillKitResult(r, k, path);
        r.ok = true;
        return r;
    }

    if (ends(".vkd")) {
        QString error;
        r.document = NativeStore::load(path, error);
        if (!r.document) {
            r.error = error;
            return r;
        }
        r.kind = QStringLiteral("vkd");
        r.ok = true;
        return r;
    }

#ifdef VIKICAD_HAS_DXF
    if (ends(".dxf") || ends(".dwg")) {
        DxfImportResult imp = ends(".dwg") ? importDwg(path) : importDxf(path);
        if (!imp.ok) {
            r.error = imp.error;
            r.detail = imp.detail;
            return r;
        }
        r.document = std::move(imp.document);
        r.kind = ends(".dwg") ? QStringLiteral("dwg") : QStringLiteral("dxf");
        r.imported = imp.imported;
        r.skipped = imp.skipped;
        r.skippedTypes = imp.skippedTypes;
        r.reader = imp.reader;
        r.dwgVersion = imp.dwgVersion;
        r.elapsedMs = imp.elapsedMs;
        // The importer's provenance is already on the document: importDwg
        // attaches its report where it is produced (core/io/DxfImporter.cpp).
        for (const Layer& l : r.document->layers())
            r.layers.append(l.name);
        // One sentence, built in ONE place (core/io/DxfImporter.cpp): version,
        // reader, counters, and the types left out by name.
        r.messages.append(dxfImportSummary(imp, path));
        // The importer's own detail carries what a counter cannot say: which
        // container was read, how many objects the map held, which types were
        // left out by name, and whether block-owned entities were counted
        // instead of instantiated. It used to be dropped on success, which is
        // exactly the silence the DWG work exists to remove.
        if (!imp.detail.isEmpty()) {
            const QStringList lines =
                imp.detail.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (int i = 0; i < lines.size() && i < 24; ++i)
                r.messages.append(lines.at(i));
        }
        r.ok = true;
        return r;
    }
#endif

    if (ends(".step") || ends(".stp")) {
        const StepResult s = importStep(path, r.document);
        if (!s.ok || !r.document) {
            r.error = s.error.isEmpty() ? QStringLiteral("STEP import failed")
                                        : s.error;
            r.document.reset();
            return r;
        }
        tagUnnamedSolids(*r.document, path);
        r.kind = QStringLiteral("step");
        r.solids = s.solids;
        r.notes = s.notes;
        r.colored = s.colored;
        r.named = s.named;
        // Say what the FILE had, so "everything is grey" is never ambiguous
        // between "no colour in the file" and "colour lost on import".
        r.messages.append(
            QStringLiteral("Imported %1 solids from %2 (%3 notes), %4")
                .arg(s.solids)
                .arg(path)
                .arg(s.notes)
                .arg(s.colored > 0 ? QStringLiteral("%1 with colour").arg(s.colored)
                                   : QStringLiteral("no colour in the file")));
        r.ok = true;
        return r;
    }

    if (ends(".igs") || ends(".iges")) {
        const StepResult s = importIges(path, r.document);
        if (!s.ok || !r.document) {
            r.error = s.error.isEmpty() ? QStringLiteral("IGES import failed")
                                        : s.error;
            r.document.reset();
            return r;
        }
        tagUnnamedSolids(*r.document, path);
        r.kind = QStringLiteral("iges");
        r.solids = s.solids;
        r.messages.append(
            QStringLiteral("Imported %1 shape(s) from IGES %2 — surface models "
                           "arrive as one viewable entity")
                .arg(s.solids)
                .arg(path));
        r.ok = true;
        return r;
    }

    if (ends(".stl")) {
        const StlResult s = importStl(path, r.document);
        if (!s.ok || !r.document) {
            r.error = s.error.isEmpty() ? QStringLiteral("STL import failed")
                                        : s.error;
            r.document.reset();
            return r;
        }
        // STL is always anonymous in its file: tag every mesh with the file
        // name, like File>Open does, so it reads in the assembly tree.
        const QString comp = QFileInfo(path).completeBaseName();
        for (const EntityId id : r.document->drawOrder())
            if (auto* se = dynamic_cast<SolidEntity*>(r.document->entity(id)))
                se->component = comp;
        r.kind = QStringLiteral("stl");
        r.solids = s.solids;
        r.triangles = s.triangles;
        r.warnings = s.warnings;
        r.messages.append(
            QStringLiteral("Imported a %1-triangle mesh from %2 — MESH2SOLID "
                           "converts it to real geometry if you need booleans")
                .arg(s.triangles)
                .arg(path));
        for (const QString& w : s.warnings)
            r.messages.append(w);
        r.ok = true;
        return r;
    }

    // EAGLE 6+ XML boards and schematics (.lbr goes through importEagle too,
    // which explains why libraries are refused). Extension first, but the
    // importer sniffs content and names the cure for v5 binaries and for
    // .sch files written by other tools.
    if (ends(".brd") || ends(".sch") || ends(".lbr")) {
        EagleImportResult imp = importEagle(path);
        if (!imp.ok) {
            r.error = imp.error;
            return r;
        }
        r.document = std::move(imp.document);
        r.kind = QStringLiteral("eagle");
        r.imported = imp.imported;
        r.skipped = imp.skipped;
        r.skippedTypes = imp.skippedTypes;
        r.sheets = imp.sheets;
        r.eagleKind = imp.kind;
        for (const Layer& l : r.document->layers())
            r.layers.append(l.name);
        QString msg = QStringLiteral("Imported %1 entities from EAGLE %2 %3")
                          .arg(imp.imported)
                          .arg(imp.kind)
                          .arg(path);
        if (imp.sheets > 1)
            msg += QStringLiteral(" (%1 sheets, side by side)").arg(imp.sheets);
        if (imp.skipped > 0)
            msg += QStringLiteral(" (%1 skipped: %2)")
                       .arg(imp.skipped)
                       .arg(imp.skippedTypes.join(QStringLiteral(", ")));
        r.messages.append(msg);
        r.ok = true;
        return r;
    }

    // Altium Designer board. Before the schematic branch: both are OLE2, and
    // the .PcbDoc header is the narrower sniff ("PCB 6.0 Binary File").
    if (ends(".pcbdoc") || looksLikePcbDoc(path)) {
        PcbDocImportResult imp = importPcbDoc(path);
        if (!imp.ok) {
            r.error = imp.error;
            return r;
        }
        r.document = std::move(imp.document);
        r.kind = QStringLiteral("pcbdoc");
        r.components = imp.stats.components;
        r.pads = imp.stats.pads;
        r.imported = imp.stats.entities;
        r.skipped = imp.stats.skipped;
        r.warnings = imp.warnings;
        r.layers = imp.stats.layers;
        QString msg = QStringLiteral("Imported Altium board %1: %2 net(s), %3 component(s), "
                                     "%4 pad(s)")
                          .arg(path)
                          .arg(imp.stats.nets)
                          .arg(imp.stats.components)
                          .arg(imp.stats.pads);
        if (imp.stats.padsWithoutNet > 0)
            msg += QStringLiteral(", %1 pad(s) without net").arg(imp.stats.padsWithoutNet);
        msg += QStringLiteral(" — %1 copper object(s), %2 net-less drawing(s)")
                   .arg(imp.stats.copperObjects)
                   .arg(imp.stats.drawings);
        r.messages.append(msg);
        r.messages.append(QStringLiteral("  connectivity is read from the file: run "
                                         "NETLIST PCB, and NETLIST CROSS <sch> against "
                                         "the schematic"));
        for (const QString& w : imp.warnings)
            r.messages.append(QStringLiteral("  %1").arg(w));
        r.ok = true;
        return r;
    }

    // KiCad 6+ schematic (s-expression), consulted only: vikiCAD draws it,
    // netlists it and plots it, and never writes it back.
    if (ends(".kicad_sch") || looksLikeKicadSch(path)) {
        KicadSchImportResult imp = importKicadSch(path);
        if (!imp.ok) {
            r.error = imp.error;
            return r;
        }
        r.document = std::move(imp.document);
        r.kind = QStringLiteral("kicadsch");
        r.imported = imp.entities;
        r.skipped = imp.skipped;
        r.skippedTypes = imp.skippedTypes;
        r.components = imp.symbols;
        r.pins = imp.pins;
        r.sheetSymbols = imp.sheets;
        r.warnings = imp.warnings;
        r.messages.append(QStringLiteral("Imported KiCad schematic %1: %2 entities, "
                                         "%3 symbol(s), %4 pin(s), %5 wire(s), "
                                         "%6 label(s), %7 junction(s)")
                              .arg(QFileInfo(path).fileName())
                              .arg(imp.entities)
                              .arg(imp.symbols)
                              .arg(imp.pins)
                              .arg(imp.wires)
                              .arg(imp.labels)
                              .arg(imp.junctions));
        if (!imp.title.isEmpty())
            r.messages.append(QStringLiteral("  sheet title: %1").arg(imp.title));
        for (const QString& w : imp.warnings)
            r.messages.append(QStringLiteral("  %1").arg(w));
        r.messages.append(QStringLiteral("  reading is one-way: no .kicad_sch is ever "
                                         "written back"));
        r.ok = true;
        return r;
    }

    // Altium Designer schematic. Extension first, then the OLE2 + FileHeader
    // sniff so a renamed file still opens and a .SchLib is refused instead of
    // drawing an empty page.
    if (ends(".schdoc") || looksLikeSchDoc(path)) {
        SchDocImportResult imp = importSchDoc(path);
        if (!imp.ok) {
            r.error = imp.error;
            return r;
        }
        r.document = std::move(imp.document);
        r.kind = QStringLiteral("schdoc");
        r.imported = imp.entities;
        r.skipped = imp.skipped;
        r.skippedTypes = imp.skippedTypes;
        r.components = imp.components;
        r.pins = imp.pins;
        r.sheetSymbols = imp.sheetSymbols;
        r.sheetSize = imp.sheetSize;
        r.warnings = imp.warnings;
        r.layers = imp.layers;
        QString msg = QStringLiteral("Imported Altium schematic %1: %2 entities, "
                                     "%3 component(s), %4 pin(s)")
                          .arg(path)
                          .arg(imp.entities)
                          .arg(imp.components)
                          .arg(imp.pins);
        if (imp.sheetSymbols > 0)
            msg += QStringLiteral(", %1 child sheet box(es)").arg(imp.sheetSymbols);
        if (!imp.sheetSize.isEmpty())
            msg += QStringLiteral(" — page %1").arg(imp.sheetSize);
        if (imp.skipped > 0)
            msg += QStringLiteral(" (%1 record(s) not drawn: %2)")
                       .arg(imp.skipped)
                       .arg(imp.skippedTypes.join(QStringLiteral(", ")));
        r.messages.append(msg);
        r.messages.append(QStringLiteral("  geometry is exact; run NETLIST for connectivity and BOM"));
        for (const QString& w : imp.warnings)
            r.messages.append(QStringLiteral("  %1").arg(w));
        r.ok = true;
        return r;
    }

    // A lone Gerber/Excellon file (any extension — .GTL, .TXT drills, .pho…)
    // opens as a one-file kit, exactly like the CLI import path. Content
    // sniff, so it never hijacks the known extensions handled above.
    if (looksLikeGerberOrExcellon(path)) {
        r.document = std::make_unique<Document>();
        const GerberKitResult k = importGerberKit(*r.document, path);
        if (!k.ok) {
            r.error = k.error;
            return r;
        }
        fillKitResult(r, k, path);
        r.ok = true;
        return r;
    }

    // Nothing matched the dispatch — fall back to the native store. The CLI
    // `open` verb historically read .vkd content whatever the extension, and
    // that behaviour must not break behind the new routing (renamed or
    // extensionless documents). A non-vkd file fails here exactly as before.
    QString error;
    r.document = NativeStore::load(path, error);
    if (!r.document) {
        r.error = error;
        return r;
    }
    r.kind = QStringLiteral("vkd");
    r.ok = true;
    return r;
}

OpenFileResult openFileAnyRaw(const QStringList& paths)
{
    OpenFileResult r;
    if (paths.isEmpty()) {
        r.error = QStringLiteral("no file to open");
        return r;
    }
    // A selection is unambiguous: every member must be fabrication data (a
    // directory is expanded and sniffed by the kit importer). Refusing the
    // stragglers by NAME beats silently dropping what the user picked.
    QStringList notFab;
    for (const QString& p : paths)
        if (!QFileInfo(p).isDir() && !looksLikeGerberOrExcellon(p))
            notFab << QFileInfo(p).fileName();
    if (!notFab.isEmpty()) {
        r.error = QStringLiteral("multi-file open is for Gerber/Excellon fabrication "
                                 "files — not fab data: %1")
                      .arg(notFab.join(QStringLiteral(", ")));
        return r;
    }
    r.document = std::make_unique<Document>();
    const GerberKitResult k = importGerberKit(*r.document, paths);
    if (!k.ok) {
        r.error = k.error;
        r.document.reset();
        return r;
    }
    fillKitResult(r, k, QStringLiteral("%1 selected file(s)").arg(paths.size()));
    r.ok = true;
    return r;
}

// ADOPTION — the one rule this file adds to the readers.
//
// An importer that builds its document inside a transaction (`.PcbDoc`,
// `.SchDoc`, a Gerber kit) leaves that transaction in the journal. Handing that
// journal to a session means the practitioner's first Ctrl+Z after File>Open
// undoes the IMPORT instead of their own last edit — measured on S5M0PCBA1
// (card t_f8ea33cf): `open board.PcbDoc --exec UNDO` answered "undid Import
// PcbDoc" and the board was blank. Every channel that OPENS a file (CLI `open`,
// the GUI companion pane, a child sheet, the cross-check readers) goes through
// here, so the rule lives once: a document returned by openFileAny() has
// nothing to undo and is "as loaded" (stateId 0). File>Import is a different
// verb and keeps its single undoable step.
OpenFileResult adoptOpened(OpenFileResult r)
{
    if (r.ok && r.document) {
        r.document->markLoaded();
        // The EDA importers name their side in OpenFileResult::kind (and the
        // EAGLE one in eagleKind). Declare it on the document from that single
        // decision; the entity tags stay the source for every older file.
        // A .vkd already carrying doc_kind keeps the kind it was saved with.
        if (!r.document->hasDocKind()) {
            pcb::DocSide side = pcb::DocSide::None;
            if (r.kind == QLatin1String("schdoc") || r.kind == QLatin1String("kicadsch")
                || (r.kind == QLatin1String("eagle")
                    && r.eagleKind == QLatin1String("schematic")))
                side = pcb::DocSide::Sheet;
            else if (r.kind == QLatin1String("pcbdoc")
                     || (r.kind == QLatin1String("eagle")
                         && r.eagleKind == QLatin1String("board")))
                side = pcb::DocSide::Board;
            if (side != pcb::DocSide::None)
                r.document->setDocKind(QLatin1String(pcb::modeDocKey(side)));
        }
    }
    return r;
}

} // namespace

OpenFileResult openFileAny(const QString& path)
{
    return adoptOpened(openFileAnyRaw(path));
}

OpenFileResult openFileAny(const QStringList& paths)
{
    return adoptOpened(openFileAnyRaw(paths));
}

} // namespace viki
