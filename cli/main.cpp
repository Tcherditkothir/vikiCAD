#include <cstdio>

#include <limits>

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocalSocket>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "OffscreenRenderer.h"
#include "anim/AnimClip.h"
#include "anim/Avatar.h"
#include "anim/Chain.h"
#include "anim/GlbExporter.h"
#include "io/WebpAnimWriter.h"
#include "query/Query.h"

#include "Version.h"
#include "cmd/CommandProcessor.h"
#include "doc/NewDocument.h"
#include "doc/SelectionSet.h"
#include "pcb/CrossSelect.h"
#ifdef VIKICAD_HAS_DXF
#include "io/DwgExporter.h"
#include "io/DxfExporter.h"
#include "io/DxfImporter.h"
#endif
#include "io/DwgRoute.h"
#include "io/ExcellonWriter.h"
#include "io/EagleImporter.h"
#include "io/FileOpen.h"
#include "io/GerberKit.h"
#include "io/GerberKitWriter.h"
#include "io/NativeStore.h"
#include "io/PdfPlotter.h"
#include "io/StepIo.h"
#include "io/StlIo.h"
#include "io/ObjIo.h"
#include "io/QueryJson.h"
#include "io/RecentFiles.h"
#include "script/ScriptRunner.h"
#include "solid/OcctOps.h"

// Headless CLI for VikiCAD. Every output is a single JSON object on stdout:
//   {"ok":true,"result":{...}}  or  {"ok":false,"error":{"code","message"}}
// so agents can pipe it straight into a JSON parser.

using namespace viki;

namespace {

int emitJson(const QJsonObject& obj)
{
    const QJsonObject root = obj;
    std::printf("%s\n", QJsonDocument(root).toJson(QJsonDocument::Compact).constData());
    return root[QStringLiteral("ok")].toBool() ? 0 : 1;
}

int emitOk(QJsonObject result)
{
    return emitJson(QJsonObject{{QStringLiteral("ok"), true},
                            {QStringLiteral("result"), result}});
}

// `detail` carries the raw log behind a refusal (LibreDWG's own dump) so the
// message can stay actionable: the noise is available, it is just not the
// sentence the user reads (docs/DWG.md).
int emitError(const QString& code, const QString& message,
              const QString& detail = QString())
{
    QJsonObject error{{QStringLiteral("code"), code},
                      {QStringLiteral("message"), message}};
    if (!detail.isEmpty())
        error[QStringLiteral("detail")] = detail;
    return emitJson(QJsonObject{{QStringLiteral("ok"), false},
                                {QStringLiteral("error"), error}});
}

int printUsage(FILE* out)
{
    std::fprintf(out,
        "usage:\n"
        "  vikicad-cli --version\n"
        "  vikicad-cli new  [--kind schematic|pcb] [--exec \"CMD ...\"]... [--run script.vks] --save-as OUT.vkd\n"
        "              (a typed new document is EMPTY and carries its kind in the\n"
        "               .vkd; --kind is the CLI twin of File > New Schematic/PCB\n"
        "               and `connect new schematic|pcb`; no --kind = DESSIN)\n"
        "  vikicad-cli open FILE.vkd [--exec \"CMD ...\"]... [--run script.vks]\n"
        "              [--save] [--save-as OUT.vkd]\n"
        "              (File>Open dispatch: also .dxf/.dwg/.step/.igs/.stl,\n"
        "               .brd/.sch/.lbr, and a Gerber kit dir/lone fab file —\n"
        "               imported documents need --save-as, never --save;\n"
        "               several Gerber/Excellon paths = one kit, a layer each)\n"
        "  vikicad-cli query FILE.vkd [--entities] [--layers] [--bounds]\n"
        "              [--notes] [--blocks] [--layouts] [--describe] [--digest]\n"
        "              [--content-digest] [--filter \"<query>\"]\n"
        "              (--digest = sha256 of the document's canonical state, the\n"
        "               identity a save/undo round-trip is judged on; --content-digest\n"
        "               = the same over the entities' content only, sorted and without\n"
        "               their ids — the instrument for an added or deleted object,\n"
        "               which legitimately renumbers every later entity; --filter =\n"
        "               the M4 query language, answered as JSON, a bad expression\n"
        "               being an error with its position and token)\n"
        "  vikicad-cli import IN.dxf|IN.dwg --save-as OUT.vkd\n"
        "  vikicad-cli dwg-route FILE.dwg   (the ONE DWG routing decision: the\n"
        "              reader that takes the file, or why it is refused; the\n"
        "              Obsidian plugin reads this instead of keeping its own\n"
        "              version table)\n"
        "  vikicad-cli import IN.brd|IN.sch|IN.lbr --save-as OUT.vkd   (EAGLE 6+ "
        "XML, viewing-grade; .lbr = grid of packages/symbols)\n"
        "  vikicad-cli import KITDIR|IN.gbr|IN.txt --save-as OUT.vkd\n"
        "              (Gerber kit: directory or single Gerber/Excellon file;\n"
        "               several Gerber/Excellon paths = one layer per file)\n"
        "  vikicad-cli export FILE.vkd OUT.dxf [--dxf-version R12|...|2018]\n"
        "  vikicad-cli export FILE.vkd OUT.dwg   (r2000, via GNU LibreDWG's "
        "dxf2dwg)\n"
        "  vikicad-cli export FILE.vkd OUT.pdf [--layout NAME] [--with-notes]\n"
        "  vikicad-cli export FILE.vkd OUT.step   (solids + notes sidecar)\n"
        "  vikicad-cli export FILE.vkd OUT.stl [--deflection MM] [--ascii]\n"
        "  vikicad-cli export FILE.vkd OUTDIR   (Gerber kit: OUTDIR exists or ends "
        "with '/'; writes <base>.GTL/... + .TXT)\n"
        "  vikicad-cli export FILE.vkd OUT.gtl|.gbs|...|.gko|.gbr|.txt "
        "[--layer NAME]   (one fab layer)\n"
        "  vikicad-cli import IN.step|IN.igs --save-as OUT.vkd\n"
        "  vikicad-cli import IN.stl  --save-as OUT.vkd   (mesh, ASCII or "
        "binary)\n"
        "  vikicad-cli recent [list|clear|forget SUBSTRING]   (recent.json store\n"
        "              through its own code: list, clear, or drop entries whose\n"
        "              path contains SUBSTRING — never edited by hand)\n"
        "  vikicad-cli connect METHOD [ARGS...]   (talk to a running GUI)\n"
        "              [--timeout MS] (reply wait window; default 10 s, env\n"
        "              VIKICAD_CONNECT_TIMEOUT; raise for heavy open/save/export)\n"
        "  vikicad-cli anim render --pose POSE.json --avatar AVATAR.json --out DIR\n"
        "              [--chain CHAIN.json] [--fps N] [--size LxH]\n"
        "              [--formats glb,webp,png] [--camera side|front|three-quarter]\n"
        "              [--no-breath]\n"
        "              (animated GLB + transparent looping WebP of a GenMov3D\n"
        "               pose3d; the chain file resolves next to the pose or in\n"
        "               ../chains/<id>.json unless --chain says otherwise)\n"
        "All output is JSON on stdout.\n");
    return out == stdout ? 0 : 2;
}

// `dwg-route FILE.dwg` — the ONE decision (core/io/DwgRoute.h): which reader
// takes this DWG, or why it is refused. Published so the Obsidian plugin reads
// the product's verdict instead of keeping a second copy of the version table
// (docs/LESSONS.md). Cheap: six bytes, no parse, no import.
int cmdDwgRoute(const QStringList& args)
{
    if (args.isEmpty() || args.first().startsWith(QLatin1String("--")))
        return emitError(QStringLiteral("E_ARGS"),
                         QStringLiteral("dwg-route needs a DWG path"));
    const QString path = args.first();
    const DwgRoute route = dwgRoute(path);
    QJsonObject result = dwgRouteJson(route);
    result[QStringLiteral("path")] = path;
    result[QStringLiteral("line")] = dwgRouteLine(route);
    return emitOk(result);
}

int cmdQuery(const QStringList& args)
{
    if (args.isEmpty())
        return emitError(QStringLiteral("E_ARGS"), QStringLiteral("query needs a file"));
    const QString path = args.first();
    QString error;
    const auto doc = NativeStore::load(path, error);
    if (!doc)
        return emitError(QStringLiteral("E_OPEN"), error);

    const bool wantEntities = args.contains(QLatin1String("--entities"));
    const bool wantLayers = args.contains(QLatin1String("--layers"));
    const bool wantBounds = args.contains(QLatin1String("--bounds"));
    const bool wantNotes = args.contains(QLatin1String("--notes"));
    const bool wantBlocks = args.contains(QLatin1String("--blocks"));
    const bool wantLayouts = args.contains(QLatin1String("--layouts"));
    const bool wantDescribe = args.contains(QLatin1String("--describe"));
    const bool wantDigest = args.contains(QLatin1String("--digest"));
    const bool wantContentDigest = args.contains(QLatin1String("--content-digest"));

    // M4 — the filter language, offline: `query FILE --filter "<expr>"`
    // answers with the objects in JSON, and a BAD expression is an ERROR with a
    // non-zero exit code (unlike the QUERY command, which reports through its
    // messages like every other command). Same parser, same evaluator.
    QString filter;
    const int filterAt = args.indexOf(QLatin1String("--filter"));
    if (filterAt >= 0) {
        if (filterAt + 1 >= args.size())
            return emitError(QStringLiteral("E_ARGS"),
                             QStringLiteral("--filter needs an expression, e.g. "
                                            "--filter \"IsPad And InNet('GND')\""));
        filter = args.at(filterAt + 1);
    }

    const bool anyFlag = wantEntities || wantLayers || wantBounds || wantNotes ||
                         wantBlocks || wantLayouts || wantDescribe || wantDigest ||
                         wantContentDigest || !filter.isEmpty();

    QJsonObject result;
    result[QStringLiteral("file")] = path;
    result[QStringLiteral("count")] = qint64(doc->entityCount());

    if (!filter.isEmpty()) {
        const query::Parsed parsed = query::parse(filter);
        if (!parsed.ok())
            return emitError(QStringLiteral("E_QUERY"), parsed.error.toString());
        const query::Result r = query::run(*doc, parsed, query::Domain::Auto, nullptr);
        if (!r.ok)
            return emitError(QStringLiteral("E_QUERY"), r.error.toString());
        result[QStringLiteral("filter")] = query::resultToJson(r);
    }

    if (wantEntities || !anyFlag)
        result[QStringLiteral("entities")] = queryjson::entitiesJson(*doc);
    if (wantDigest)
        result[QStringLiteral("digest")] = queryjson::documentDigest(*doc);
    if (wantContentDigest)
        result[QStringLiteral("contentDigest")] = queryjson::contentDigest(*doc);
    if (wantLayers)
        result[QStringLiteral("layers")] = queryjson::layersJson(*doc);
    if (wantBounds)
        result[QStringLiteral("bounds")] = queryjson::boundsJson(*doc);
    if (wantNotes)
        result[QStringLiteral("notes")] = queryjson::notesJson(*doc);
    if (wantBlocks)
        result[QStringLiteral("blocks")] = queryjson::blocksJson(*doc);
    if (wantLayouts)
        result[QStringLiteral("layouts")] = queryjson::layoutsJson(*doc);
    if (wantDescribe)
        result[QStringLiteral("describe")] = queryjson::describeJson(*doc);
    return emitOk(result);
}

int cmdNewOrOpen(const QString& verb, QStringList args)
{
    std::unique_ptr<Document> doc;
    QString openedPath;
    // File>Open parity lines from the importer (issue #11) + whether the
    // opened document came from an importer (a bare `--save` would overwrite
    // the SOURCE file with a .vkd payload — only --save-as makes sense).
    QStringList preMessages;
    bool importedDoc = false;
    // How many source paths fed this open (a fab selection is > 1): `--save`
    // (no path) has no single target for a multi-source open.
    int openSources = 1;
    // Kept past the open branch so the reply can mirror the `import` verb's
    // counters (kind, solids/triangles, imported/skipped, files/entities):
    // `open f.stl` and `import f.stl` must READ ALIKE whichever channel an
    // agent picked, otherwise the numbers an agent already trusts from one
    // verb look missing in the other. Stays empty for the `new` verb.
    OpenFileResult loaded;

    if (verb == QLatin1String("open")) {
        if (args.isEmpty() || args.first().startsWith(QLatin1String("--")))
            return emitError(QStringLiteral("E_ARGS"), QStringLiteral("open needs a file"));
        // Paths in a ROW are one open: several Gerber/Excellon files are a fab
        // selection (File>Open multi-select parity) — one layer per file.
        QStringList paths{args.takeFirst()};
        while (!args.isEmpty() && !args.first().startsWith(QLatin1String("--")))
            paths << args.takeFirst();
        openedPath = paths.first();
        openSources = int(paths.size());
        // Issue #11: `open` dispatches by extension exactly like the GUI's
        // File>Open (one behaviour for every channel) — .vkd loads natively,
        // any other CAD/EDA/fab file goes through its importer. Importer
        // summary lines and warnings land in the reply's `messages`.
        loaded = paths.size() == 1 ? openFileAny(paths.first()) : openFileAny(paths);
        if (!loaded.ok)
            return emitError(QStringLiteral("E_OPEN"), loaded.error, loaded.detail);
        doc = std::move(loaded.document);
        preMessages = loaded.messages;
        importedDoc = loaded.kind != QLatin1String("vkd");
    } else {
        // `new --kind schematic|pcb` — a NEW TYPED document from the same core
        // routine the File>New actions and `connect new KIND` call. No --kind
        // is the unchanged Ctrl+N behaviour: a bare DESSIN document.
        QString kind;
        for (int i = 0; i < args.size();) {
            if (args[i] == QLatin1String("--kind")) {
                if (i + 1 >= args.size())
                    return emitError(QStringLiteral("E_ARGS"),
                                     QStringLiteral("--kind needs schematic or pcb"));
                kind = args[i + 1];
                args.removeAt(i);
                args.removeAt(i);
            } else if (args[i].startsWith(QLatin1String("--kind="))) {
                kind = args[i].mid(7);
                args.removeAt(i);
            } else {
                ++i;
            }
        }
        if (kind.isEmpty()) {
            doc = std::make_unique<Document>();
        } else {
            NewDocumentResult made = newDocument(kind);
            if (!made.document)
                return emitError(QStringLiteral("E_ARGS"), made.error);
            doc = std::move(made.document);
        }
    }

    SelectionSet selection;
    CommandContext ctx(*doc, selection);
    CommandProcessor processor(ctx);
    registerBuiltinCommands(processor);

    int executed = 0;
    QString saveAs;
    bool save = false;

    for (int i = 0; i < args.size(); ++i) {
        const QString& a = args[i];
        if (a == QLatin1String("--exec")) {
            if (++i >= args.size())
                return emitError(QStringLiteral("E_ARGS"), QStringLiteral("--exec needs a value"));
            // `;` separates complete commands on one --exec (issue #2): each
            // part is its own submission, in order, first failure aborts.
            // A trailing/empty segment (stray `;`) is ignored.
            const QStringList parts =
                args[i].split(QLatin1Char(';'), Qt::SkipEmptyParts);
            for (const QString& part : parts) {
                const QString line = part.trimmed();
                if (line.isEmpty())
                    continue;
                const auto r = processor.submit(line, /*strict=*/true);
                if (!r.ok)
                    return emitError(QStringLiteral("E_EXEC"),
                                     QStringLiteral("%1 (in --exec: %2)")
                                         .arg(r.error, line));
                ++executed;
            }
        } else if (a == QLatin1String("--run")) {
            if (++i >= args.size())
                return emitError(QStringLiteral("E_ARGS"), QStringLiteral("--run needs a file"));
            const auto r = runScriptFile(processor, args[i]);
            if (!r.ok)
                return emitError(QStringLiteral("E_SCRIPT"),
                                 QStringLiteral("line %1: %2").arg(r.lineNumber).arg(r.error));
            ++executed;
        } else if (a == QLatin1String("--save")) {
            save = true;
        } else if (a == QLatin1String("--save-as")) {
            if (++i >= args.size())
                return emitError(QStringLiteral("E_ARGS"), QStringLiteral("--save-as needs a path"));
            saveAs = args[i];
        } else {
            return emitError(QStringLiteral("E_ARGS"), QStringLiteral("unknown option: %1").arg(a));
        }
    }

    QString savedTo;
    if (!saveAs.isEmpty())
        savedTo = saveAs;
    else if (save && !openedPath.isEmpty())
        savedTo = openedPath;
    if (save && openedPath.isEmpty() && saveAs.isEmpty())
        return emitError(QStringLiteral("E_ARGS"),
                         QStringLiteral("new document: use --save-as, not --save"));
    // A multi-source open has no single target: `--save` would overwrite the
    // FIRST source file with .vkd content.
    if (save && saveAs.isEmpty() && openSources > 1)
        return emitError(QStringLiteral("E_ARGS"),
                         QStringLiteral("multi-file open: use --save-as OUT.vkd"));
    // Issue #11 guard: an imported document (`open f.stl --save`) must never
    // overwrite its SOURCE file with .vkd content — name the working verbs.
    if (savedTo == openedPath && importedDoc)
        return emitError(QStringLiteral("E_ARGS"),
                         QStringLiteral("cannot --save over the imported source file %1 — "
                                        "use --save-as OUT.vkd")
                             .arg(openedPath));
    if (!savedTo.isEmpty()) {
        QString error;
        if (!NativeStore::save(*doc, savedTo, error))
            return emitError(QStringLiteral("E_SAVE"), error);
    }

    QJsonObject result;
    result[QStringLiteral("executed")] = executed;
    result[QStringLiteral("entityCount")] = qint64(doc->entityCount());
    // The SAME pure function the GUI chip, the title and `query ui.mode.doc`
    // read — no verb may answer a different mode for the same document.
    result[QStringLiteral("mode")] =
        QLatin1String(pcb::modeDocKey(pcb::sideOf(*doc)));
    if (!savedTo.isEmpty())
        result[QStringLiteral("savedTo")] = savedTo;
    // Issue #14: the successful save names the container it wrote, so a reply
    // never leaves the format to be inferred from the extension.
    if (!savedTo.isEmpty())
        result[QStringLiteral("format")] = QStringLiteral("vkd");
    // `open` reports how it dispatched AND mirrors the `import` verb's
    // counters (issue #11): an agent that reached for `open f.stl` reads the
    // same numbers as one that used `import f.stl` — same key names, same
    // meaning. `dispatch` is the only addition ("vkd" = native store, so a
    // renamed/extensionless document is never a silent mystery).
    if (!loaded.kind.isEmpty()) {
        result[QStringLiteral("dispatch")] = loaded.kind;
        if (loaded.files > 0 || loaded.entities > 0) { // Gerber kit
            result[QStringLiteral("files")] = loaded.files;
            result[QStringLiteral("entities")] = loaded.entities;
        }
        if (loaded.solids > 0)
            result[QStringLiteral("solids")] = loaded.solids;
        if (loaded.triangles > 0)
            result[QStringLiteral("triangles")] = loaded.triangles;
        if (loaded.imported > 0)
            result[QStringLiteral("imported")] = loaded.imported;
        if (loaded.skipped > 0)
            result[QStringLiteral("skipped")] = loaded.skipped;
        if (loaded.notes > 0)
            result[QStringLiteral("sidecarNotes")] = loaded.notes;
        if (loaded.colored > 0)
            result[QStringLiteral("colored")] = loaded.colored;
        if (loaded.named > 0)
            result[QStringLiteral("named")] = loaded.named;
        if (loaded.sheets > 0)
            result[QStringLiteral("sheets")] = loaded.sheets;
        if (!loaded.eagleKind.isEmpty()) // EAGLE board vs schematic
            result[QStringLiteral("kind")] = loaded.eagleKind;
        if (!loaded.layers.isEmpty())
            result[QStringLiteral("layers")] = QJsonArray::fromStringList(loaded.layers);
        if (!loaded.skippedTypes.isEmpty())
            result[QStringLiteral("skippedTypes")] =
                QJsonArray::fromStringList(loaded.skippedTypes);
        // What read a `.dwg` (reader + generation) and how long it took: the
        // `open` reply carries the same facts as `import`, so an agent never
        // has to guess which path produced the numbers.
        if (!loaded.dwgVersion.isEmpty()) {
            result[QStringLiteral("dwgVersion")] = loaded.dwgVersion;
            result[QStringLiteral("reader")] = loaded.reader;
        }
        if (!loaded.dwgVersion.isEmpty() && loaded.elapsedMs > 0)
            result[QStringLiteral("elapsedMs")] = double(loaded.elapsedMs);
        if (!loaded.warnings.isEmpty())
            result[QStringLiteral("warnings")] = QJsonArray::fromStringList(loaded.warnings);
    }
    QJsonArray messages;
    for (const QString& m : preMessages) // importer parity lines first
        messages.append(m);
    for (const QString& m : ctx.messages())
        messages.append(m);
    result[QStringLiteral("messages")] = messages;
    return emitOk(result);
}

// Saves an imported Gerber kit and emits the `import` reply: the source-file
// -> layer mapping (what scripts/gerber-export-diff.sh pairs on), files /
// entities / layers in paint order, and the skipped/warning lines. Shared by
// the directory / single-file kit branch and the multi-file selection branch,
// so both reply with exactly the same shape.
int saveKitAndEmit(Document& doc, const GerberKitResult& r, const QString& outPath)
{
    if (!r.ok)
        return emitError(QStringLiteral("E_GERBERKIT"), r.error);
    QString error;
    if (!NativeStore::save(doc, outPath, error))
        return emitError(QStringLiteral("E_SAVE"), error);
    QJsonObject result;
    result[QStringLiteral("files")] = int(r.files.size());
    result[QStringLiteral("entities")] = r.entities;
    result[QStringLiteral("savedTo")] = outPath;
    QJsonArray layers;
    for (const QString& l : r.layers)
        layers.append(l);
    result[QStringLiteral("layers")] = layers;
    // Source-file -> layer mapping: what the export-vs-original diff
    // (scripts/gerber-export-diff.sh) pairs files with — the original
    // GKO may be a keepout while OUR .GKO carries the elected Outline.
    QJsonArray fileLayers;
    for (const auto& f : r.files)
        fileLayers.append(QJsonObject{{QStringLiteral("file"),
                                       QFileInfo(f.path).fileName()},
                                      {QStringLiteral("layer"), f.layerName},
                                      {QStringLiteral("drill"), f.isDrill}});
    result[QStringLiteral("fileLayers")] = fileLayers;
    QJsonArray skipped;
    for (const QString& s : r.skipped)
        skipped.append(s);
    result[QStringLiteral("skipped")] = skipped;
    QJsonArray warnings;
    for (const QString& w : r.warnings)
        warnings.append(w);
    result[QStringLiteral("warnings")] = warnings;
    return emitOk(result);
}

int cmdImport(const QStringList& args)
{
    // One or more inputs. `import A.GTL B.GBL --save-as OUT.vkd` is the
    // multi-file fab selection (File>Open multi-select parity); the other
    // importers stay single-file.
    const int asIdx = args.indexOf(QLatin1String("--save-as"));
    if (asIdx < 1 || asIdx + 1 >= args.size())
        return emitError(QStringLiteral("E_ARGS"),
                         QStringLiteral("usage: import IN.dxf|IN.step|KITDIR|"
                                        "IN.gbr [MORE.gbr ...] --save-as OUT.vkd"));
    const QStringList inPaths = args.mid(0, asIdx);
    const QString outPath = args.at(asIdx + 1);
    const QString inPath = inPaths.first();

    // Gerber kit: a directory, or any single file that is neither DXF/DWG,
    // STEP nor STL (the kit importer sniffs Gerber/Excellon content and reports
    // a clear error for anything else).
    const bool dxfLike = inPath.endsWith(QLatin1String(".dxf"), Qt::CaseInsensitive) ||
                         inPath.endsWith(QLatin1String(".dwg"), Qt::CaseInsensitive);
    const bool stepLike = inPath.endsWith(QLatin1String(".step"), Qt::CaseInsensitive) ||
                          inPath.endsWith(QLatin1String(".stp"), Qt::CaseInsensitive);
    const bool stlLike = inPath.endsWith(QLatin1String(".stl"), Qt::CaseInsensitive);
    const bool eagleLike =
        inPath.endsWith(QLatin1String(".brd"), Qt::CaseInsensitive) ||
        inPath.endsWith(QLatin1String(".sch"), Qt::CaseInsensitive) ||
        inPath.endsWith(QLatin1String(".lbr"), Qt::CaseInsensitive);
    const bool igesLike =
        inPath.endsWith(QLatin1String(".igs"), Qt::CaseInsensitive) ||
        inPath.endsWith(QLatin1String(".iges"), Qt::CaseInsensitive);
    // Several inputs = a fab SELECTION: one layer per Gerber/Excellon file,
    // paint order and outline election across the whole set, ONE transaction.
    // The other formats have single-file importers, so a mixed selection is
    // refused by name rather than half-imported.
    if (inPaths.size() > 1) {
        QStringList notFab;
        for (const QString& p : inPaths)
            if (!looksLikeGerberOrExcellon(p))
                notFab << QFileInfo(p).fileName();
        if (!notFab.isEmpty())
            return emitError(QStringLiteral("E_ARGS"),
                             QStringLiteral("multi-file import is for Gerber/Excellon "
                                            "fabrication files — not fab data: %1")
                                 .arg(notFab.join(QStringLiteral(", "))));
        Document doc;
        const GerberKitResult r = importGerberKit(doc, inPaths);
        return saveKitAndEmit(doc, r, outPath);
    }

    if (QFileInfo(inPath).isDir() ||
        (!dxfLike && !stepLike && !stlLike && !eagleLike && !igesLike)) {
        Document doc;
        const GerberKitResult r = importGerberKit(doc, inPath);
        return saveKitAndEmit(doc, r, outPath);
    }

#ifndef VIKICAD_HAS_DXF
    if (dxfLike)
        return emitError(QStringLiteral("E_NODXF"),
                         QStringLiteral("built without DXF support"));
#endif

    if (stepLike || igesLike) {
        std::unique_ptr<Document> doc;
        const StepResult r = igesLike ? importIges(inPath, doc)
                                      : importStep(inPath, doc);
        if (!r.ok)
            return emitError(igesLike ? QStringLiteral("E_IGES")
                                      : QStringLiteral("E_STEP"), r.error);
        QString error;
        if (!NativeStore::save(*doc, outPath, error))
            return emitError(QStringLiteral("E_SAVE"), error);
        return emitOk(QJsonObject{{QStringLiteral("solids"), r.solids},
                                  {QStringLiteral("sidecarNotes"), r.notes},
                                  // What the FILE carried: "colored: 0" means the
                                  // STEP has no colour, not that we dropped it.
                                  {QStringLiteral("colored"), r.colored},
                                  {QStringLiteral("named"), r.named},
                                  {QStringLiteral("savedTo"), outPath}});
    }

    if (stlLike) {
        std::unique_ptr<Document> doc;
        const StlResult r = importStl(inPath, doc);
        if (!r.ok)
            return emitError(QStringLiteral("E_STL"), r.error);
        QString error;
        if (!NativeStore::save(*doc, outPath, error))
            return emitError(QStringLiteral("E_SAVE"), error);
        QJsonObject result{{QStringLiteral("solids"), r.solids},
                           {QStringLiteral("triangles"), r.triangles},
                           {QStringLiteral("savedTo"), outPath}};
        // Import advisories (issue #4): the mesh vs STEP-export warning.
        if (!r.warnings.isEmpty())
            result[QStringLiteral("warnings")] =
                QJsonArray::fromStringList(r.warnings);
        return emitOk(result);
    }

    if (eagleLike) {
        const EagleImportResult r = importEagle(inPath);
        if (!r.ok)
            return emitError(QStringLiteral("E_EAGLE"), r.error);
        QString error;
        if (!NativeStore::save(*r.document, outPath, error))
            return emitError(QStringLiteral("E_SAVE"), error);
        QJsonObject result;
        result[QStringLiteral("kind")] = r.kind;
        result[QStringLiteral("imported")] = r.imported;
        result[QStringLiteral("skipped")] = r.skipped;
        QJsonArray skippedTypes;
        for (const QString& t : r.skippedTypes)
            skippedTypes.append(t);
        result[QStringLiteral("skippedTypes")] = skippedTypes;
        if (r.sheets > 0)
            result[QStringLiteral("sheets")] = r.sheets;
        result[QStringLiteral("savedTo")] = outPath;
        QJsonArray layers;
        for (const Layer& l : r.document->layers())
            layers.append(l.name);
        result[QStringLiteral("layers")] = layers;
        return emitOk(result);
    }

#ifdef VIKICAD_HAS_DXF
    DxfImportResult r = inPath.endsWith(QLatin1String(".dwg"), Qt::CaseInsensitive)
                            ? importDwg(inPath)
                            : importDxf(inPath);
    if (!r.ok)
        return emitError(QStringLiteral("E_IMPORT"), r.error, r.detail);
    QString error;
    if (!NativeStore::save(*r.document, outPath, error))
        return emitError(QStringLiteral("E_SAVE"), error);

    QJsonObject result;
    result[QStringLiteral("imported")] = r.imported;
    result[QStringLiteral("skipped")] = r.skipped;
    QJsonArray skippedTypes;
    for (const QString& t : r.skippedTypes)
        skippedTypes.append(t);
    result[QStringLiteral("skippedTypes")] = skippedTypes;
    if (!r.typeCounts.isEmpty()) {
        // Native DWG reader: one entry per entity type it actually mapped, so
        // a palier is judged type by type (docs/DWG_NATIF.md §5).
        QJsonObject perType;
        QStringList keys = r.typeCounts.keys();
        keys.sort();
        for (const QString& k : keys)
            perType[k] = r.typeCounts.value(k);
        result[QStringLiteral("typeCounts")] = perType;
    }
    result[QStringLiteral("savedTo")] = outPath;
    QJsonArray layers;
    for (const Layer& l : r.document->layers())
        layers.append(l.name);
    result[QStringLiteral("layers")] = layers;
    // What read the file, published as fields as well as on the message line:
    // a caller that reads only JSON still learns that an AC1027 came in
    // natively in 1,4 s instead of inferring it from a count.
    if (!r.dwgVersion.isEmpty()) {
        result[QStringLiteral("dwgVersion")] = r.dwgVersion;
        result[QStringLiteral("reader")] = r.reader;
    }
    if (r.elapsedMs > 0)
        result[QStringLiteral("elapsedMs")] = double(r.elapsedMs);
    // The importer's own account of the read — which container, how many
    // objects, which types were left out by name, how many block-owned
    // entities were counted instead of instantiated. Published so an
    // instrument never has to trust a bare counter. The summary line leads so
    // `messages` alone answers "what read it, and how much".
    {
        QJsonArray msgs;
        msgs.append(dxfImportSummary(r, inPath));
        if (!r.detail.isEmpty()) {
            const QStringList lines =
                r.detail.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
            for (const QString& line : lines)
                msgs.append(line);
        }
        result[QStringLiteral("messages")] = msgs;
    }
    return emitOk(result);
#else
    return emitError(QStringLiteral("E_NODXF"),
                     QStringLiteral("built without DXF support"));
#endif
}

// Result JSON for the fab exports (kit directory or single layer).
QJsonObject fabFilesJson(const GerberKitExportResult& r)
{
    QJsonObject out;
    QJsonArray files;
    for (const GerberKitExportFile& f : r.files)
        files.append(QJsonObject{{QStringLiteral("path"), f.path},
                                 {QStringLiteral("layers"),
                                  QJsonArray::fromStringList(f.layers)},
                                 {QStringLiteral("drill"), f.isDrill},
                                 {QStringLiteral("entities"), f.entities},
                                 {QStringLiteral("skipped"), f.skipped}});
    out[QStringLiteral("files")] = files;
    out[QStringLiteral("skippedLayers")] = QJsonArray::fromStringList(r.skippedLayers);
    out[QStringLiteral("warnings")] = QJsonArray::fromStringList(r.warnings);
    return out;
}

// Gerber kit (OUT is a directory) or one fab layer (OUT has a fab extension).
// Returns -1 when OUT is neither — the caller falls through to DXF & co.
int cmdExportFab(const QString& inPath, const QString& outPath,
                 const QStringList& args)
{
    static const QStringList kFabExts{
        QStringLiteral("gtl"), QStringLiteral("gbl"), QStringLiteral("gts"),
        QStringLiteral("gbs"), QStringLiteral("gto"), QStringLiteral("gbo"),
        QStringLiteral("gtp"), QStringLiteral("gbp"), QStringLiteral("gko"),
        QStringLiteral("gbr"), QStringLiteral("ger"), QStringLiteral("txt"),
        QStringLiteral("drl")};
    const QString suffix = QFileInfo(outPath).suffix().toLower();
    const bool kitDir =
        QFileInfo(outPath).isDir() || outPath.endsWith(QLatin1Char('/'));
    if (!kitDir && !kFabExts.contains(suffix))
        return -1;

    QString error;
    const auto doc = NativeStore::load(inPath, error);
    if (!doc)
        return emitError(QStringLiteral("E_OPEN"), error);

    if (kitDir) {
        const GerberKitExportResult r = exportGerberKit(
            *doc, outPath, QFileInfo(inPath).completeBaseName());
        if (!r.ok)
            return emitError(QStringLiteral("E_GERBERKIT"), r.error);
        QJsonObject result = fabFilesJson(r);
        result[QStringLiteral("savedTo")] = outPath;
        return emitOk(result);
    }

    QString layerName;
    const int li = args.indexOf(QLatin1String("--layer"));
    if (li >= 0 && li + 1 < args.size())
        layerName = args[li + 1];
    if (layerName.isEmpty()) {
        const QStringList candidates = layersForKitExtension(*doc, suffix);
        if (candidates.isEmpty())
            return emitError(
                QStringLiteral("E_LAYER"),
                QStringLiteral("no layer matches .%1 — name one with --layer")
                    .arg(suffix));
        if (candidates.size() > 1 &&
            !(suffix == QLatin1String("txt") || suffix == QLatin1String("drl")))
            return emitError(QStringLiteral("E_LAYER"),
                             QStringLiteral("ambiguous .%1 (%2) — name one with "
                                            "--layer")
                                 .arg(suffix, candidates.join(QLatin1String(", "))));
        if (candidates.size() > 1) {
            // Drill file: several drill layers group into ONE Excellon file
            // (plated + NPTH sections), like the kit export.
            const ExcellonExportResult r = exportExcellon(*doc, candidates, outPath);
            if (!r.ok)
                return emitError(QStringLiteral("E_GERBEREXPORT"), r.error);
            return emitOk(QJsonObject{
                {QStringLiteral("savedTo"), outPath},
                {QStringLiteral("layers"), QJsonArray::fromStringList(candidates)},
                {QStringLiteral("drill"), true},
                {QStringLiteral("holes"), r.holes},
                {QStringLiteral("tools"), r.tools},
                {QStringLiteral("skipped"), r.skipped},
                {QStringLiteral("warnings"),
                 QJsonArray::fromStringList(r.warnings)}});
        }
        layerName = candidates.first();
    }
    const GerberKitExportResult r = exportFabLayer(*doc, layerName, outPath);
    if (!r.ok)
        return emitError(QStringLiteral("E_GERBEREXPORT"), r.error);
    QJsonObject result = fabFilesJson(r);
    result[QStringLiteral("savedTo")] = outPath;
    return emitOk(result);
}

int cmdExport(const QStringList& args)
{
    if (args.size() >= 2) {
        const int fab = cmdExportFab(args[0], args[1], args);
        if (fab >= 0)
            return fab;
    }
#ifndef VIKICAD_HAS_DXF
    (void)args;
    return emitError(QStringLiteral("E_NODXF"), QStringLiteral("built without DXF support"));
#else
    if (args.size() < 2)
        return emitError(QStringLiteral("E_ARGS"),
                         QStringLiteral("usage: export FILE.vkd OUT.dxf [--dxf-version V]"));
    const QString inPath = args[0];
    const QString outPath = args[1];
    QString version = QStringLiteral("2013");
    const int vi = args.indexOf(QLatin1String("--dxf-version"));
    if (vi >= 0 && vi + 1 < args.size())
        version = args[vi + 1];

    QString error;
    const auto doc = NativeStore::load(inPath, error);
    if (!doc)
        return emitError(QStringLiteral("E_OPEN"), error);

    if (outPath.endsWith(QLatin1String(".step"), Qt::CaseInsensitive) ||
        outPath.endsWith(QLatin1String(".stp"), Qt::CaseInsensitive)) {
        const StepResult r = exportStep(*doc, outPath);
        if (!r.ok)
            return emitError(QStringLiteral("E_STEP"), r.error);
        return emitOk(QJsonObject{{QStringLiteral("savedTo"), outPath},
                                  {QStringLiteral("solids"), r.solids},
                                  {QStringLiteral("sidecarNotes"), r.notes}});
    }

    if (outPath.endsWith(QLatin1String(".stl"), Qt::CaseInsensitive)) {
        double deflection = 0.1;
        const int di = args.indexOf(QLatin1String("--deflection"));
        if (di >= 0 && di + 1 < args.size())
            deflection = args[di + 1].toDouble();
        const bool ascii = args.contains(QLatin1String("--ascii"));
        const StlResult r = exportStl(*doc, outPath, deflection, ascii);
        if (!r.ok)
            return emitError(QStringLiteral("E_STL"), r.error);
        return emitOk(QJsonObject{{QStringLiteral("savedTo"), outPath},
                                  {QStringLiteral("solids"), r.solids},
                                  {QStringLiteral("format"),
                                   ascii ? QStringLiteral("ascii")
                                         : QStringLiteral("binary")}});
    }

    if (outPath.endsWith(QLatin1String(".obj"), Qt::CaseInsensitive)) {
        double deflection = 0.1;
        const int di = args.indexOf(QLatin1String("--deflection"));
        if (di >= 0 && di + 1 < args.size())
            deflection = args[di + 1].toDouble();
        const ObjResult r = exportObj(*doc, outPath, deflection);
        if (!r.ok)
            return emitError(QStringLiteral("E_OBJ"), r.error);
        // mtl/materials let a caller (the Obsidian viewer) know whether there is
        // a material library to load beside the OBJ.
        return emitOk(QJsonObject{{QStringLiteral("savedTo"), outPath},
                                  {QStringLiteral("solids"), r.solids},
                                  {QStringLiteral("vertices"), r.vertices},
                                  {QStringLiteral("faces"), r.faces},
                                  {QStringLiteral("materials"), r.materials},
                                  {QStringLiteral("mtl"), r.mtlPath}});
    }

    if (outPath.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) {
        QString layoutName;
        const int li = args.indexOf(QLatin1String("--layout"));
        if (li >= 0 && li + 1 < args.size())
            layoutName = args[li + 1];
        Layout* layout = nullptr;
        if (!layoutName.isEmpty()) {
            layout = doc->layoutByName(layoutName);
            if (!layout)
                return emitError(QStringLiteral("E_LAYOUT"),
                                 QStringLiteral("no layout named %1").arg(layoutName));
        } else if (!doc->layouts().empty()) {
            layout = const_cast<Layout*>(&doc->layouts().front());
        }
        Layout autoLayout;
        if (!layout) {
            // No layout defined: fit everything on A4 landscape.
            autoLayout.name = QStringLiteral("AUTO");
            Viewport vp;
            vp.x = vp.y = 10;
            vp.w = 277;
            vp.h = 190;
            const BBox2d ext = doc->extents();
            if (ext.isValid()) {
                vp.center = ext.center();
                vp.scale = 0.95 * std::min(vp.w / std::max(ext.width(), 1e-6),
                                           vp.h / std::max(ext.height(), 1e-6));
            }
            autoLayout.viewports.push_back(vp);
            layout = &autoLayout;
        }
        if (!plotToPdf(*doc, *layout, outPath, error,
                       args.contains(QLatin1String("--with-notes"))))
            return emitError(QStringLiteral("E_PLOT"), error);
        return emitOk(QJsonObject{{QStringLiteral("savedTo"), outPath},
                                  {QStringLiteral("layout"), layout->name},
                                  {QStringLiteral("paper"),
                                   QJsonArray{layout->paperW, layout->paperH}}});
    }

    if (outPath.endsWith(QLatin1String(".dwg"), Qt::CaseInsensitive)) {
        const DwgExportResult r = exportDwg(*doc, outPath);
        if (!r.ok)
            return emitError(QStringLiteral("E_DWG"), r.error);
        QJsonObject result;
        result[QStringLiteral("savedTo")] = outPath;
        result[QStringLiteral("exported")] = r.exported;
        result[QStringLiteral("skipped")] = r.skipped;
        QJsonArray st;
        for (const QString& t : r.skippedTypes)
            st.append(t);
        result[QStringLiteral("skippedTypes")] = st;
        result[QStringLiteral("tool")] = r.tool;
        return emitOk(result);
    }

    // GUI/IPC parity (G3 closure): an unrecognized extension must NOT fall
    // back to DXF silently — "export FILE.vkd gerbers" (forgotten trailing
    // '/') used to write a DXF file NAMED "gerbers" with ok:true, a trap
    // when the caller believes a kit directory was produced.
    if (!outPath.endsWith(QLatin1String(".dxf"), Qt::CaseInsensitive))
        return emitError(
            QStringLiteral("E_FORMAT"),
            QStringLiteral("unsupported export format: '%1' — use .dxf, "
                           ".dwg, .step/.stp, .stl, .obj, .pdf, a fab "
                           "extension (.gtl/.gbr/.txt/...), or a kit "
                           "directory (must exist or end with '/')")
                .arg(QFileInfo(outPath).fileName()));

    const DxfExportResult r = exportDxf(*doc, outPath, version);
    if (!r.ok)
        return emitError(QStringLiteral("E_EXPORT"), r.error);

    QJsonObject result;
    result[QStringLiteral("exported")] = r.exported;
    result[QStringLiteral("skipped")] = r.skipped;
    QJsonArray st;
    for (const QString& t : r.skippedTypes)
        st.append(t);
    result[QStringLiteral("skippedTypes")] = st;
    result[QStringLiteral("savedTo")] = outPath;
    result[QStringLiteral("dxfVersion")] = version;
    return emitOk(result);
#endif
}

int cmdConnect(const QStringList& args)
{
    if (args.isEmpty())
        return emitError(QStringLiteral("E_ARGS"),
                         QStringLiteral("connect needs a method: ping|exec|query|open|"
                                        "save|screenshot|view3d|viewdir|pick3d|"
                                        "export|insertstep|sketchface|anim|companion|pick2d|"
                                        "nets|drc|boardsetup|ruleinspector|drop|tab|recent|"
                                        "new|library|passerelle"));
    // rest[0] is the METHOD (the old code read args.first()); --timeout may
    // appear anywhere (connect open FILE --timeout 900 or before the method).
    QStringList rest = args;
    // Issue #10: the CLI is a SYNCHRONOUS RPC client — it gives up after a
    // window of socket silence while the GUI only answers once the whole
    // method finished (loadFile for open/insertstep, the whole kit for
    // export, the BREP serialization for save). Big documents blow through
    // the fixed 10 s window and the caller saw a fake E_TIMEOUT while the
    // open was still progressing fine. The read window is now flag- and
    // env-tunable, with generous per-method defaults for the heavy verbs
    // (a 270 MB .vkd of 112 OCC solids measured ~1-5 min here).
    int readTimeout = 10000;
    for (int i = 0; i < rest.size();) {
        if (rest[i] == QLatin1String("--timeout")) {
            if (i + 1 >= rest.size())
                return emitError(QStringLiteral("E_ARGS"),
                                 QStringLiteral("--timeout needs a value in milliseconds"));
            bool ok = false;
            const qint64 v = rest[i + 1].toLongLong(&ok);
            if (!ok || v <= 0)
                return emitError(QStringLiteral("E_ARGS"),
                                 QStringLiteral("bad --timeout value: %1 (milliseconds, > 0)")
                                     .arg(rest[i + 1]));
            readTimeout = static_cast<int>(qMin<qint64>(v, std::numeric_limits<int>::max()));
            rest.removeAt(i);
            rest.removeAt(i);
        } else if (rest[i].startsWith(QLatin1String("--"))) {
            return emitError(QStringLiteral("E_ARGS"),
                             QStringLiteral("unknown connect option: %1 (only --timeout MS)")
                                 .arg(rest[i]));
        } else {
            ++i; // positional tokens stay for the method dispatch below
        }
    }
    bool okEnv = false;
    const qint64 envTimeout =
        qEnvironmentVariableIntValue("VIKICAD_CONNECT_TIMEOUT", &okEnv);
    if (okEnv && envTimeout > 0)
        readTimeout = static_cast<int>(qMin<qint64>(envTimeout, qint64(std::numeric_limits<int>::max())));

    const QString method = rest.isEmpty() ? QString() : rest.first();
    QJsonObject params;
    if (method == QLatin1String("exec") && rest.size() > 1)
        params[QStringLiteral("line")] = QStringList(rest.mid(1)).join(QLatin1Char(' '));
    // `connect new schematic|pcb` — the IPC twin of File > New Schematic/PCB
    // and `new --kind`. One positional kind; a refusal is answered by name.
    else if (method == QLatin1String("new") && rest.size() > 1)
        params[QStringLiteral("kind")] = rest[1];
    // t_1e902acf — `connect recent [show|hide|clear]` : pop the File>Open
    // recent sub-menu (non-modal), hide it, or clear the list. No argument =
    // the raw list (same as `query recent`).
    else if (method == QLatin1String("recent")) {
        if (rest.size() > 1)
            params[QStringLiteral("action")] = rest[1];
        // `connect recent shot PATH` — grab the popped sub-menu to a PNG.
        if (rest.size() > 2 && rest[1] == QLatin1String("shot"))
            params[QStringLiteral("path")] = rest[2];
    }
    else if (method == QLatin1String("query") && rest.size() > 1) {
        params[QStringLiteral("kind")] = rest[1];
        // `query pick X Y [companion]` — the pick stack at a WORLD point,
        // answered by the canvas itself (E2), optionally for the E5 companion
        // view. Two numbers, so no key=value syntax is needed.
        if (rest[1] == QLatin1String("pick") && rest.size() > 3) {
            params[QStringLiteral("x")] = rest[2].toDouble();
            params[QStringLiteral("y")] = rest[3].toDouble();
            if (rest.contains(QLatin1String("companion")))
                params[QStringLiteral("target")] = QStringLiteral("companion");
        }
    }
    else if (method == QLatin1String("open") && rest.size() > 2) {
        // Several paths = one open of a SELECTION. The window routes it by
        // CONTENT (t_bd5a0302): every member fab -> one kit, one layer per file;
        // otherwise one TAB PER DOCUMENT, a refusal named in the command bar. The
        // reply and the command-bar messages read exactly as if the same files
        // had been picked in the dialog.
        QJsonArray paths;
        for (int i = 1; i < rest.size(); ++i)
            paths.append(rest[i]);
        params[QStringLiteral("paths")] = paths;
    }
    // t_59a9787d — `connect drop PATH [PATH...]` simulates a file-manager drop
    // on the window: ONE file of the other side opens the companion pane,
    // anything else replaces the document / opens a fab selection as one kit.
    // Prouvable headless, no mouse involved.
    // LIB-14 — `connect drop library KIND NAME X Y` is the library-row drop:
    // same funnel, at a world point, so the gesture needs no mouse either.
    else if (method == QLatin1String("drop") && rest.size() > 1
             && rest[1] == QLatin1String("library")) {
        if (rest.size() > 2)
            params[QStringLiteral("library")] = rest[2];
        if (rest.size() > 3)
            params[QStringLiteral("name")] = rest[3];
        if (rest.size() > 4)
            params[QStringLiteral("x")] = rest[4].toDouble();
        if (rest.size() > 5)
            params[QStringLiteral("y")] = rest[5].toDouble();
    }
    else if (method == QLatin1String("drop") && rest.size() > 1) {
        QJsonArray paths;
        for (int i = 1; i < rest.size(); ++i)
            paths.append(rest[i]);
        params[QStringLiteral("paths")] = paths;
    }
    // t_f8cdf536 — `connect tab list|open FILE|activate N|close [N]` : the
    // DOCUMENT tabs without a mouse. `activate` answers with the selection and
    // the camera the tab came back with, so a restore is measurable.
    else if (method == QLatin1String("tab")) {
        if (rest.size() > 1)
            params[QStringLiteral("action")] = rest[1];
        if (rest.size() > 2 && rest[1] == QLatin1String("open"))
            params[QStringLiteral("path")] = rest[2];
        if (rest.size() > 2 && (rest[1] == QLatin1String("activate") ||
                                rest[1] == QLatin1String("close")))
            params[QStringLiteral("index")] = rest[2].toInt();
    }
    else if ((method == QLatin1String("open") || method == QLatin1String("save") ||
              method == QLatin1String("screenshot") ||
              method == QLatin1String("insertstep") ||
              method == QLatin1String("export")) &&
             rest.size() > 1) {
        params[QStringLiteral("path")] = rest[1];
        // `screenshot PATH clean` = 2D capture without overlay decorations
        // (grid/axes/crosshair) — geometry only, for reference image diffs.
        if (method == QLatin1String("screenshot") && rest.size() > 2 &&
            rest[2] == QLatin1String("clean"))
            params[QStringLiteral("overlays")] = false;
        // `screenshot PATH window` = the WHOLE window (both panes, docks and the
        // painted captions): the side-by-side capture of the schematic↔PCB link.
        if (method == QLatin1String("screenshot") && rest.contains(QLatin1String("window")))
            params[QStringLiteral("window")] = true;
        // `export OUT.gts <layer>` = one fab layer by name (else the layer is
        // resolved from the extension; a directory path exports the whole kit).
        if (method == QLatin1String("export") && rest.size() > 2)
            params[QStringLiteral("layer")] = rest[2];
    }
    else if (method == QLatin1String("view3d") && rest.size() > 1)
        params[QStringLiteral("on")] = rest[1] != QLatin1String("off");
    // E5 — the companion view: `companion FILE` opens the other side beside the
    // document, `companion` (no argument) reports / `companion -` closes it.
    else if (method == QLatin1String("companion")) {
        params[QStringLiteral("path")] =
            rest.size() > 1 && rest[1] != QLatin1String("-") ? rest[1] : QString();
    }
    // E5 — the CLICK gesture at a world point: `pick2d X Y [companion] [shift]`.
    else if (method == QLatin1String("pick2d") && rest.size() > 2) {
        params[QStringLiteral("x")] = rest[1].toDouble();
        params[QStringLiteral("y")] = rest[2].toDouble();
        params[QStringLiteral("target")] =
            rest.contains(QLatin1String("companion")) ? QStringLiteral("companion")
                                                      : QStringLiteral("primary");
        params[QStringLiteral("keep")] = rest.contains(QLatin1String("shift"));
        // `pick2d X Y [companion] [shift] [double]`: the double-click gesture, which
        // with a companion open is the cross-navigation.
        if (rest.contains(QLatin1String("double")))
            params[QStringLiteral("double")] = true;
    }
    else if (method == QLatin1String("viewdir") && rest.size() > 1)
        params[QStringLiteral("name")] = rest[1]; // TOP/FRONT/.../ISO
    // E4 — the Board Setup panel and the rules inspector, as a harness sees
    // them: `boardsetup state|tab N|capture PATH`, `ruleinspector state|capture
    // PATH`. The reply is the panel's OWN state (the numbers the screenshot
    // shows), so a proof compares the screen with the command line instead of
    // reading pixels.
    else if ((method == QLatin1String("boardsetup") || method == QLatin1String("ruleinspector"))
             && rest.size() > 1) {
        params[QStringLiteral("action")] = rest[1];
        if (rest[1] == QLatin1String("capture") && rest.size() > 2)
            params[QStringLiteral("path")] = rest[2];
        if (rest[1] == QLatin1String("tab") && rest.size() > 2)
            params[QStringLiteral("index")] = rest[2].toInt();
    }
    else if (method == QLatin1String("pick3d") && rest.size() > 2) {
        params[QStringLiteral("x")] = rest[1].toInt();
        params[QStringLiteral("y")] = rest[2].toInt();
    }
    // Timeline panel: `anim load POSE AVATAR [CHAIN]`, `anim frame N`,
    // `anim play|stop|clear|status`.
    else if (method == QLatin1String("anim") && rest.size() > 1) {
        params[QStringLiteral("action")] = rest[1];
        if (rest[1] == QLatin1String("load")) {
            if (rest.size() > 2)
                params[QStringLiteral("pose")] = rest[2];
            if (rest.size() > 3)
                params[QStringLiteral("avatar")] = rest[3];
            if (rest.size() > 4)
                params[QStringLiteral("chain")] = rest[4];
        } else if (rest[1] == QLatin1String("frame") && rest.size() > 2) {
            params[QStringLiteral("frame")] = rest[2].toInt();
        }
    }
    // M10 — the Nets tree: `nets [show] [filter TEXT] [activate net|component|object KEY]`,
    // and the DRC list: `drc [show] [row N]`. Same shape as `anim`: drive the panel
    // headlessly and read back its own state.
    else if (method == QLatin1String("nets")) {
        for (int i = 1; i < rest.size(); ++i) {
            const QString w = rest[i];
            if (w == QLatin1String("show"))
                params[QStringLiteral("show")] = true;
            else if (w == QLatin1String("expand"))
                params[QStringLiteral("expand")] = true;
            else if (w == QLatin1String("filter") && i + 1 < rest.size())
                params[QStringLiteral("filter")] = rest[++i];
            else if (w == QLatin1String("activate") && i + 2 < rest.size()) {
                params[QStringLiteral("activate")] = QJsonObject{
                    {QStringLiteral("kind"), rest[i + 1]},
                    {QStringLiteral("key"), rest[i + 2]},
                };
                i += 2;
            }
        }
    }
    else if (method == QLatin1String("drc")) {
        for (int i = 1; i < rest.size(); ++i) {
            const QString w = rest[i];
            if (w == QLatin1String("show"))
                params[QStringLiteral("show")] = true;
            else if (w == QLatin1String("row") && i + 1 < rest.size())
                params[QStringLiteral("row")] = rest[++i].toInt();
        }
    }
    // LIB-13 — `library [show] [filter TEXT] [select symbol|footprint|model3d NAME]
    // [place] [footcheck] [capture PATH]`: the same slots a click drives.
    else if (method == QLatin1String("library")) {
        for (int i = 1; i < rest.size(); ++i) {
            const QString w = rest[i];
            if (w == QLatin1String("show"))
                params[QStringLiteral("show")] = true;
            else if (w == QLatin1String("filter") && i + 1 < rest.size())
                params[QStringLiteral("filter")] = rest[++i];
            else if (w == QLatin1String("select") && i + 2 < rest.size()) {
                params[QStringLiteral("select")] = QJsonObject{
                    {QStringLiteral("kind"), rest[i + 1]},
                    {QStringLiteral("name"), rest[i + 2]},
                };
                i += 2;
            }
            else if (w == QLatin1String("place"))
                params[QStringLiteral("place")] = true;
            else if (w == QLatin1String("footcheck"))
                params[QStringLiteral("footcheck")] = true;
            else if (w == QLatin1String("refresh"))
                params[QStringLiteral("refresh")] = true;
            else if (w == QLatin1String("expand")) {
                params[QStringLiteral("expand")] = true;
                if (i + 1 < rest.size() && rest[i + 1] == QLatin1String("false")) {
                    params[QStringLiteral("expand")] = false;
                    ++i;
                }
            }
            else if (w == QLatin1String("capture") && i + 1 < rest.size())
                params[QStringLiteral("capture")] = rest[++i];
        }
    }

    // PASSERELLE (t_45cbcfde) — the agent dock: `passerelle [show] [transport
    // hermes|endpoint] [profile NAME] [session NAME] [base-url URL] [model NAME]
    // [api-key-env VAR] [context [on|off]] [new-session] [fake] [capture PATH]
    // [send TEXT...]`. `fake` installs the in-process echo backend.
    else if (method == QLatin1String("passerelle")) {
        for (int i = 1; i < rest.size(); ++i) {
            const QString w = rest[i];
            if (w == QLatin1String("show"))
                params[QStringLiteral("show")] = true;
            else if (w == QLatin1String("fake"))
                params[QStringLiteral("fake")] = true;
            else if (w == QLatin1String("new-session"))
                params[QStringLiteral("newSession")] = true;
            else if (w == QLatin1String("resend"))
                params[QStringLiteral("resend")] = true;
            else if (w == QLatin1String("context")) {
                if (i + 1 < rest.size() &&
                    (rest[i + 1] == QLatin1String("on") ||
                     rest[i + 1] == QLatin1String("off"))) {
                    params[QStringLiteral("joinContext")] =
                        rest[i + 1] == QLatin1String("on");
                    ++i;
                } else {
                    params[QStringLiteral("context")] = true;
                }
            } else if (w == QLatin1String("transport") && i + 1 < rest.size())
                params[QStringLiteral("transport")] = rest[++i];
            else if (w == QLatin1String("profile") && i + 1 < rest.size())
                params[QStringLiteral("profile")] = rest[++i];
            else if (w == QLatin1String("session") && i + 1 < rest.size())
                params[QStringLiteral("session")] = rest[++i];
            else if (w == QLatin1String("base-url") && i + 1 < rest.size())
                params[QStringLiteral("baseUrl")] = rest[++i];
            else if (w == QLatin1String("model") && i + 1 < rest.size())
                params[QStringLiteral("model")] = rest[++i];
            else if (w == QLatin1String("api-key-env") && i + 1 < rest.size())
                params[QStringLiteral("apiKeyEnv")] = rest[++i];
            else if (w == QLatin1String("capture") && i + 1 < rest.size())
                params[QStringLiteral("capture")] = rest[++i];
            else if (w == QLatin1String("send")) {
                params[QStringLiteral("send")] =
                    QStringList(rest.mid(i + 1)).join(QLatin1Char(' '));
                break;
            }
        }
    }

    QLocalSocket socket;
    // Same name the GUI listens on: VIKICAD_SOCKET lets a harness (or a second
    // instance) address ITS OWN window instead of whatever owns "vikicad".
    socket.connectToServer(
        qEnvironmentVariable("VIKICAD_SOCKET", QStringLiteral("vikicad")));
    if (!socket.waitForConnected(2000))
        return emitError(QStringLiteral("E_CONNECT"),
                         QStringLiteral("no running VikiCAD GUI (socket '%1')")
                             .arg(qEnvironmentVariable("VIKICAD_SOCKET",
                                                       QStringLiteral("vikicad"))));
    const QJsonObject req{{QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                          {QStringLiteral("id"), 1},
                          {QStringLiteral("method"), method},
                          {QStringLiteral("params"), params}};
    socket.write(QJsonDocument(req).toJson(QJsonDocument::Compact) + "\n");
    socket.flush();
    // Large replies (e.g. query entities with BREP solids) arrive in several
    // chunks: keep reading until the full newline-terminated line is buffered,
    // otherwise a partial line parses as an empty JSON object.
    // Issue #10: the GUI answers only once the whole method finished, so the
    // FIRST waitForReadyRead is the one that must survive a long open — and
    // every later one just awaits the next chunk of an already-flowing reply.
    // The silence budget therefore RESETS on every chunk: a live transfer is
    // never killed mid-flight, a silent GUI aborts after the window.
    const int silenceBudget = readTimeout > 10000 ? readTimeout : 10000;
    while (!socket.canReadLine())
        if (!socket.waitForReadyRead(silenceBudget))
            return emitError(
                QStringLiteral("E_TIMEOUT"),
                QStringLiteral("no response within %1 ms (tune with connect "
                               "--timeout MS or VIKICAD_CONNECT_TIMEOUT)")
                    .arg(silenceBudget));
    const QJsonObject resp = QJsonDocument::fromJson(socket.readLine()).object();
    if (resp.contains(QStringLiteral("error")))
        return emitError(QStringLiteral("E_RPC"),
                         resp[QStringLiteral("error")]
                             .toObject()[QStringLiteral("message")]
                             .toString());
    return emitOk(resp[QStringLiteral("result")].toObject());
}

// The GenMov3D contract wants a clear message on stderr on failure (its
// pipeline raises flags from it); the repo convention wants the JSON error
// on stdout. Serve both.
int animError(const QString& code, const QString& message)
{
    std::fprintf(stderr, "%s\n", message.toUtf8().constData());
    return emitError(code, message);
}

int cmdAnim(const QStringList& argsIn)
{
    QStringList args = argsIn;
    if (args.isEmpty() || args.first() != QLatin1String("render"))
        return animError(QStringLiteral("E_ARGS"),
                         QStringLiteral("anim: only \"anim render\" exists "
                                        "(see --help)"));
    args.removeFirst();

    QString posePath, avatarPath, outDir, chainPath;
    QString formats = QStringLiteral("glb,webp");
    QString cameraName = QStringLiteral("side");
    int fpsOverride = 0;
    int width = 512, height = 640;
    bool breath = true;
    for (int i = 0; i < args.size(); ++i) {
        const QString& a = args[i];
        const auto value = [&](const char* opt) -> QString {
            Q_UNUSED(opt);
            // A following "--flag" is a MISSING value, not a value: without
            // this check `--pose --no-breath` silently ate the flag.
            if (++i >= args.size()
                || args[i].startsWith(QLatin1String("--"))) {
                i = args.size(); // trips the "needs a value" guard below
                return QString();
            }
            return args[i];
        };
        if (a == QLatin1String("--pose")) {
            posePath = value("--pose");
        } else if (a == QLatin1String("--avatar")) {
            avatarPath = value("--avatar");
        } else if (a == QLatin1String("--out")) {
            outDir = value("--out");
        } else if (a == QLatin1String("--chain")) {
            chainPath = value("--chain");
        } else if (a == QLatin1String("--fps")) {
            fpsOverride = value("--fps").toInt();
            if (fpsOverride < 12 || fpsOverride > 60)
                return animError(QStringLiteral("E_ARGS"),
                                 QStringLiteral("--fps must be an integer "
                                                "in [12, 60]"));
        } else if (a == QLatin1String("--size")) {
            const QStringList parts =
                value("--size").split(QLatin1Char('x'));
            width = parts.value(0).toInt();
            height = parts.value(1).toInt();
            if (parts.size() != 2 || width < 16 || height < 16
                || width > 4096 || height > 4096)
                return animError(QStringLiteral("E_ARGS"),
                                 QStringLiteral("--size wants LxH between "
                                                "16x16 and 4096x4096"));
        } else if (a == QLatin1String("--formats")) {
            formats = value("--formats");
        } else if (a == QLatin1String("--camera")) {
            cameraName = value("--camera");
        } else if (a == QLatin1String("--no-breath")) {
            breath = false;
        } else {
            return animError(QStringLiteral("E_ARGS"),
                             QStringLiteral("unknown option: %1").arg(a));
        }
        if (i >= args.size())
            return animError(QStringLiteral("E_ARGS"),
                             QStringLiteral("%1 needs a value").arg(a));
    }
    if (posePath.isEmpty() || avatarPath.isEmpty() || outDir.isEmpty())
        return animError(QStringLiteral("E_ARGS"),
                         QStringLiteral("anim render needs --pose, "
                                        "--avatar and --out"));

    bool wantGlb = false, wantWebp = false, wantPng = false;
    for (const QString& f : formats.split(QLatin1Char(','))) {
        const QString fmt = f.trimmed().toLower();
        if (fmt == QLatin1String("glb"))
            wantGlb = true;
        else if (fmt == QLatin1String("webp"))
            wantWebp = true;
        else if (fmt == QLatin1String("png"))
            wantPng = true;
        else if (!fmt.isEmpty())
            return animError(QStringLiteral("E_ARGS"),
                             QStringLiteral("--formats accepts glb, webp, "
                                            "png (got \"%1\")")
                                 .arg(fmt));
    }
    if (!wantGlb && !wantWebp && !wantPng)
        return animError(QStringLiteral("E_ARGS"),
                         QStringLiteral("--formats selected no output at "
                                        "all"));
    anim::CameraView camera = anim::CameraView::Side;
    if (cameraName == QLatin1String("front"))
        camera = anim::CameraView::Front;
    else if (cameraName == QLatin1String("three-quarter"))
        camera = anim::CameraView::ThreeQuarter;
    else if (cameraName != QLatin1String("side"))
        return animError(QStringLiteral("E_ARGS"),
                         QStringLiteral("--camera accepts side, front or "
                                        "three-quarter"));

    // Avatar first: its height_m rescales the chain.
    const anim::AvatarResult avatarRes = anim::loadAvatarFile(avatarPath);
    if (!avatarRes.ok)
        return animError(QStringLiteral("E_ANIM"), avatarRes.error);

    // Peek the pose file for the chain id, then resolve the chain file.
    QFile poseFile(posePath);
    if (!poseFile.open(QIODevice::ReadOnly))
        return animError(QStringLiteral("E_ANIM"),
                         QStringLiteral("pose3d: cannot read %1")
                             .arg(posePath));
    QJsonParseError perr{};
    const QJsonDocument poseDoc =
        QJsonDocument::fromJson(poseFile.readAll(), &perr);
    if (!poseDoc.isObject())
        return animError(QStringLiteral("E_ANIM"),
                         QStringLiteral("pose3d: %1: invalid JSON (%2)")
                             .arg(posePath, perr.errorString()));
    const QString chainId =
        poseDoc.object().value(QLatin1String("chain")).toString();
    if (chainPath.isEmpty()) {
        const QDir poseDir = QFileInfo(posePath).dir();
        const QStringList candidates = {
            poseDir.filePath(chainId + QStringLiteral(".json")),
            poseDir.filePath(QStringLiteral("../chains/") + chainId
                             + QStringLiteral(".json")),
        };
        for (const QString& c : candidates)
            if (QFileInfo::exists(c)) {
                chainPath = c;
                break;
            }
        if (chainPath.isEmpty())
            return animError(
                QStringLiteral("E_ANIM"),
                QStringLiteral("chain \"%1\" not found (tried %2) — pass "
                               "--chain FILE")
                    .arg(chainId,
                         candidates.join(QStringLiteral(", "))));
    }
    const anim::ChainResult chainRes =
        anim::loadChainFile(chainPath, avatarRes.spec.heightM);
    if (!chainRes.ok)
        return animError(QStringLiteral("E_ANIM"), chainRes.error);
    if (avatarRes.spec.chainId != chainRes.chain.id)
        return animError(
            QStringLiteral("E_ANIM"),
            QStringLiteral("avatar \"%1\" dresses chain \"%2\" but the "
                           "chain file is \"%3\"")
                .arg(avatarRes.spec.id, avatarRes.spec.chainId,
                     chainRes.chain.id));

    const anim::ClipResult clipRes =
        anim::clipFromJson(poseDoc.object(), chainRes.chain);
    if (!clipRes.ok)
        return animError(QStringLiteral("E_ANIM"), clipRes.error);
    anim::AnimClip clip = clipRes.clip;
    if (fpsOverride > 0)
        clip.fps = fpsOverride;

    anim::ProviderResult provider =
        anim::makeAvatarProvider(avatarRes.spec);
    if (!provider.ok)
        return animError(QStringLiteral("E_ANIM"), provider.error);

    if (!QDir().mkpath(outDir))
        return animError(QStringLiteral("E_ANIM"),
                         QStringLiteral("cannot create output directory "
                                        "%1")
                             .arg(outDir));
    const QDir out(outDir);

    QJsonArray warnings;
    for (const QString& w : chainRes.warnings + avatarRes.warnings
             + clipRes.warnings
             + anim::avatarChainWarnings(avatarRes.spec, chainRes.chain))
        warnings.append(w);

    QJsonObject result;
    result.insert(QStringLiteral("id"), clip.id);
    result.insert(QStringLiteral("fps"), clip.fps);
    result.insert(QStringLiteral("durationS"), clip.duration());
    result.insert(QStringLiteral("camera"), cameraName);

    if (wantGlb) {
        const QString glbPath =
            out.filePath(clip.id + QStringLiteral(".glb"));
        const anim::GlbResult glb =
            anim::exportGlb(chainRes.chain, clip, *provider.provider,
                            avatarRes.spec, glbPath);
        if (!glb.ok)
            return animError(QStringLiteral("E_ANIM"), glb.error);
        result.insert(QStringLiteral("glb"), glbPath);
        result.insert(QStringLiteral("glbBytes"),
                      static_cast<double>(glb.bytes));
        result.insert(QStringLiteral("triangles"), glb.triangles);
    }

    if (wantWebp || wantPng) {
        anim::OffscreenRenderer renderer;
        if (!renderer.valid())
            return animError(
                QStringLiteral("E_ANIM"),
                QStringLiteral("offscreen rendering needs a reachable "
                               "display (%1)")
                    .arg(renderer.initError()));
        anim::RenderOptions options;
        options.width = width;
        options.height = height;
        options.camera = camera;
        options.applyBreath = breath;

        const int loopCount =
            (clip.loop == anim::LoopMode::Hold) ? 1 : 0;
        std::unique_ptr<WebpAnimStream> webp;
        if (wantWebp)
            webp = std::make_unique<WebpAnimStream>(width, height,
                                                    loopCount);
        int pngCount = 0;
        QString sinkError;
        const auto sink = [&](int frame, const QImage& image) {
            if (wantPng) {
                const QString pngPath = out.filePath(
                    clip.id
                    + QStringLiteral("-f%1.png")
                          .arg(frame, 4, 10, QLatin1Char('0')));
                if (!image.save(pngPath)) {
                    sinkError = QStringLiteral("cannot write %1")
                                    .arg(pngPath);
                    return false;
                }
                ++pngCount;
            }
            if (webp) {
                const int ts =
                    qRound(frame * 1000.0 / clip.fps);
                if (!webp->addFrame(image, ts)) {
                    sinkError = webp->error();
                    return false;
                }
            }
            return true;
        };
        const anim::RenderClipResult rendered =
            renderer.renderClip(chainRes.chain, clip, *provider.provider,
                                avatarRes.spec, options, sink);
        if (!sinkError.isEmpty())
            return animError(QStringLiteral("E_ANIM"), sinkError);
        if (!rendered.ok)
            return animError(QStringLiteral("E_ANIM"), rendered.error);
        result.insert(QStringLiteral("frameCount"), rendered.frames);
        if (wantPng)
            result.insert(QStringLiteral("pngs"), pngCount);
        if (webp) {
            const QString webpPath =
                out.filePath(clip.id + QStringLiteral(".webp"));
            const WebpAnimResult assembled = webp->finish(
                webpPath,
                qRound(rendered.frames * 1000.0 / clip.fps));
            if (!assembled.ok)
                return animError(QStringLiteral("E_ANIM"),
                                 assembled.error);
            result.insert(QStringLiteral("webp"), webpPath);
            result.insert(QStringLiteral("webpBytes"),
                          static_cast<double>(assembled.bytes));
        }
    }

    result.insert(QStringLiteral("warnings"), warnings);
    return emitOk(result);
}

} // namespace

int cmdRecent(const QStringList& argsIn)
{
    // OUVRIR-FICHIER (t_a27ebb22) — the recent-files store through its own code
    // (never by hand): list | clear | forget SUBSTRING. `forget` drops the
    // entries whose path contains SUBSTRING (e.g. test scratch paths leaked by
    // a harness), keeping every real entry and its counters.
    const QString action = argsIn.isEmpty() ? QStringLiteral("list") : argsIn.first();
    RecentFiles rf;
    QString error;
    if (!rf.load(&error))
        return emitError(QStringLiteral("E_RECENT"), error);
    if (action == QLatin1String("list")) {
        QJsonObject result = rf.toJson();
        result.insert(QStringLiteral("ok"), true);
        result.insert(QStringLiteral("path"), RecentFiles::defaultPath());
        return emitOk(result);
    }
    if (action == QLatin1String("clear")) {
        const int before = int(rf.entries().size());
        rf.clear();
        if (!rf.save(&error))
            return emitError(QStringLiteral("E_RECENT"), error);
        return emitOk(QJsonObject{{QStringLiteral("ok"), true},
                                  {QStringLiteral("action"), action},
                                  {QStringLiteral("removed"), before},
                                  {QStringLiteral("count"), 0},
                                  {QStringLiteral("path"), RecentFiles::defaultPath()}});
    }
    if (action == QLatin1String("forget")) {
        if (argsIn.size() < 2 || argsIn.at(1).isEmpty())
            return emitError(QStringLiteral("E_ARGS"),
                             QStringLiteral("recent forget needs a path substring"));
        const int removed = rf.forgetMatching(argsIn.at(1));
        if (!rf.save(&error))
            return emitError(QStringLiteral("E_RECENT"), error);
        QJsonObject result = rf.toJson();
        result.insert(QStringLiteral("ok"), true);
        result.insert(QStringLiteral("action"), action);
        result.insert(QStringLiteral("substring"), argsIn.at(1));
        result.insert(QStringLiteral("removed"), removed);
        result.insert(QStringLiteral("path"), RecentFiles::defaultPath());
        return emitOk(result);
    }
    return emitError(QStringLiteral("E_ARGS"),
                     QStringLiteral("unknown recent action: %1 (list|clear|forget SUBSTRING)")
                         .arg(action));
}

int main(int argc, char** argv)
{
    // Headless but font-capable (text metrics, PDF plotting).
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    QStringList args = QGuiApplication::arguments();
    args.removeFirst();

    if (args.isEmpty())
        return printUsage(stderr);

    const QString verb = args.takeFirst();
    if (verb == QLatin1String("--version"))
        return emitOk(QJsonObject{{QStringLiteral("app"), QStringLiteral("vikicad-cli")},
                                  {QStringLiteral("version"), QLatin1String(versionString())},
                                  {QStringLiteral("sha"), QLatin1String(versionSha())},
                                  {QStringLiteral("occt"), QLatin1String(occtVersionString())},
                                  {QStringLiteral("occtSmoke"), occtSmokeTest()}});
    if (verb == QLatin1String("--help"))
        return printUsage(stdout);
    if (verb == QLatin1String("query"))
        return cmdQuery(args);
    if (verb == QLatin1String("new") || verb == QLatin1String("open"))
        return cmdNewOrOpen(verb, args);
    if (verb == QLatin1String("import"))
        return cmdImport(args);
    if (verb == QLatin1String("dwg-route"))
        return cmdDwgRoute(args);
    if (verb == QLatin1String("export"))
        return cmdExport(args);
    if (verb == QLatin1String("connect"))
        return cmdConnect(args);
    if (verb == QLatin1String("anim"))
        return cmdAnim(args);
    if (verb == QLatin1String("recent"))
        return cmdRecent(args);

    return emitError(QStringLiteral("E_UNKNOWN_VERB"),
                     QStringLiteral("unknown verb: %1").arg(verb));
}
