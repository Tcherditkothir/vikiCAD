#include "CommandProcessor.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>

#include "io/ComponentArchive.h"
#include "io/ComponentLibrary.h"
#include "io/NativeStore.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/Footcheck.h"
#include "pcb/Footprint3d.h"
#include "pcb/FootprintLib.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"
#include "sch/SymbolLib.h"

// IMPORTLIB — A REAL COMPONENT ARCHIVE IN (card LIB-7).
//
//   IMPORTLIB <archive.zip|dossier>                      inventory only
//   IMPORTLIB <archive.zip|dossier> <bibliothèque>       inventory, choose, import
//   IMPORTLIB <archive.zip|dossier> <bibliothèque> TOL <mm>
//   IMPORTLIB <archive.zip|dossier> <bibliothèque> CLEARANCE <mm> MARGIN <mm>
//
// This is the command the whole LIB-chantier exists for. UltraLibrarian and
// SnapEDA deliver ONE component as a ZIP holding SEVERAL formats (Altium, KiCad,
// EAGLE, PADS, CADSTAR…), a STEP body and a datasheet PDF — and until now a
// vikiCAD user who downloaded one had no way in.
//
// THE ORDER IS THE CONTRACT, and every stage says what it found before the next
// one acts:
//   1. INVENTORY — what the archive holds, format by format, with sizes; nothing
//      is imported before this has been printed;
//   2. CHOICE — Altium `.PcbLib`/`.IntLib` first, KiCad `.kicad_mod` second
//      (io/ComponentArchive.h states the reason); when BOTH are shipped, both are
//      read and COMPARED (pad count, designators, positions, sizes) — a vendor
//      whose two formats disagree is a fact, not a detail;
//   3. ENTRY — footprint + (when shipped) symbol + (when shipped) 3D body, each
//      written as a native library document and RE-READ, linked in the trio index
//      (io/ComponentLibrary.h); what the package does NOT ship is NAMED, never
//      completed by invention;
//   4. CONTROL — FOOTCHECK runs on what was imported, and a failure is REPORTED,
//      never silently repaired (pcb/Footcheck.h).
namespace viki {
namespace {

// What the 3D leg of the entry did, and why — the three states the report must
// be able to tell apart: bound to a file on disk, stated but not carried, absent.
struct ModelBinding {
    pcb::FootprintModelRef ref;
    QByteArray bytes;   // the body to write, when one was found
    QString leaf;       // the file name under 3d/
    QString provenance; // "the reference the source states" | "the archive's only STEP" | ""
    QString note;       // the sentence the report prints
};

// Where the footprint's 3D reference points into the package. The rules, in
// order — each one NAMED in `note`:
//   1. the source states a reference AND the package carries that file name;
//   2. the source states one AND the body travelled inside the Altium library
//      (`.IntLib` embedded stream) — written out;
//   3. the source states one AND the package ships exactly one STEP: bound by
//      convention, and the report says the NAME did not match;
//   4. the source states none AND the package ships exactly one STEP: the same
//      convention, said out loud;
//   5. otherwise: no model, and the reason.
// Nothing is ever bound to a file the package does not carry.
ModelBinding bindModel(const io::NativeFootprint& footprint, const io::PackagePlan& plan)
{
    ModelBinding binding;
    const QString stem = io::libraryFileStem(footprint.name);

    const auto onlyStep = [&plan]() -> const io::PackageFile* {
        return plan.steps.size() == 1 ? &plan.steps.front() : nullptr;
    };
    const auto stepNamed = [&plan](const QString& name) -> const io::PackageFile* {
        const QString leaf = QFileInfo(name).fileName();
        for (const io::PackageFile& f : plan.steps) {
            if (QFileInfo(f.entryName).fileName().compare(leaf, Qt::CaseInsensitive) == 0)
                return &f;
        }
        return nullptr;
    };

    if (footprint.statedRef.stated()) {
        binding.ref = footprint.statedRef;
        if (!footprint.embeddedModelBytes.isEmpty()) {
            binding.bytes = footprint.embeddedModelBytes;
            binding.leaf = stem + QLatin1Char('_')
                         + QFileInfo(footprint.statedRef.path).fileName();
            binding.provenance = QStringLiteral("the body embedded in the library");
            return binding;
        }
        if (const io::PackageFile* match = stepNamed(footprint.statedRef.path)) {
            QFile f(match->path);
            if (f.open(QIODevice::ReadOnly)) {
                binding.bytes = f.readAll();
                f.close();
            }
            binding.leaf = stem + QLatin1Char('_') + QFileInfo(match->entryName).fileName();
            binding.provenance = QStringLiteral("the reference the source states ('%1')")
                                     .arg(footprint.statedRef.path);
            if (binding.bytes.isEmpty())
                binding.note = QStringLiteral("the stated model '%1' could not be read")
                                   .arg(match->entryName);
            return binding;
        }
        if (const io::PackageFile* single = onlyStep()) {
            QFile f(single->path);
            if (f.open(QIODevice::ReadOnly)) {
                binding.bytes = f.readAll();
                f.close();
            }
            binding.leaf = stem + QLatin1Char('_') + QFileInfo(single->entryName).fileName();
            // The placement the source states belongs to ITS model; binding a
            // different file keeps it and SAYS so.
            binding.provenance = QStringLiteral(
                "the archive's only STEP (the stated name '%1' is not in the package)")
                                     .arg(footprint.statedRef.path);
            return binding;
        }
        binding.note = QStringLiteral(
            "the source states the 3D model '%1' and the package carries no STEP by that name "
            "(%2 STEP file(s) in the package)")
                           .arg(footprint.statedRef.path)
                           .arg(plan.steps.size());
        return binding;
    }

    if (const io::PackageFile* single = onlyStep()) {
        QFile f(single->path);
        if (f.open(QIODevice::ReadOnly)) {
            binding.bytes = f.readAll();
            f.close();
        }
        binding.leaf = stem + QLatin1Char('_') + QFileInfo(single->entryName).fileName();
        binding.ref.path = binding.leaf; // replaced by "3d/<leaf>" below
        binding.ref.source = footprint.sourceFormat;
        binding.provenance = QStringLiteral("the archive's only STEP (the footprint states none)");
        return binding;
    }
    if (!plan.steps.empty()) {
        QStringList names;
        for (const io::PackageFile& f : plan.steps)
            names << f.entryName;
        binding.note = QStringLiteral(
            "the package ships %1 STEP file(s) and the footprint states none — no model is "
            "bound, because choosing one would be a guess: %2")
                           .arg(plan.steps.size())
                           .arg(names.join(QStringLiteral(", ")));
        return binding;
    }
    binding.note = QStringLiteral("no STEP model in the package");
    return binding;
}

// The entry state, as one line: what the library now holds for this component.
QString entryStateLine(const QString& footprint, bool hasSymbol, bool hasModel, bool hasPdf)
{
    QStringList parts;
    parts << QStringLiteral("footprint yes");
    parts << (hasSymbol ? QStringLiteral("symbol yes") : QStringLiteral("symbol NO"));
    parts << (hasModel ? QStringLiteral("3D model yes") : QStringLiteral("3D model NO"));
    parts << (hasPdf ? QStringLiteral("datasheet in the package")
                     : QStringLiteral("no datasheet in the package"));
    const bool complete = hasSymbol && hasModel;
    return QStringLiteral("  entry '%1': %2 — %3")
        .arg(footprint, parts.join(QStringLiteral(", ")),
             complete ? QStringLiteral("complete")
                      : QStringLiteral("INCOMPLETE (named, never completed by invention)"));
}

class ImportLibCommand : public Command {
public:
    const char* name() const override { return "IMPORTLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Component archive (.zip) or the folder it unpacks to, "
                                         "then optionally the library folder to write into "
                                         "([TOL <mm>] [CLEARANCE <mm>] [MARGIN <mm>]):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList args;
        if (v.kind == InputValue::Kind::Text)
            args = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QString source;
        QString destination;
        double toleranceMm = 0.01;     // the comparison's, stated in the report
        double heightTolMm = pcb::kModelHeightToleranceMm; // FOOTCHECK's
        bool haveClearance = false;
        double clearanceMm = 0.0;
        QString clearanceSource;
        double marginMm = 0.0;

        for (int i = 0; i < args.size(); ++i) {
            const QString& a = args.at(i);
            const bool hasNext = i + 1 < args.size();
            const auto millimetres = [&](double& out) {
                bool ok = false;
                const double mm = hasNext ? args.at(i + 1).toDouble(&ok) : 0.0;
                if (!ok || mm < 0.0)
                    return false;
                out = mm;
                ++i;
                return true;
            };
            if (a.compare(QLatin1String("TOL"), Qt::CaseInsensitive) == 0) {
                if (!millimetres(toleranceMm)) {
                    ctx.info(QStringLiteral("IMPORTLIB: TOL takes a millimetre value"));
                    return Step::cancelled();
                }
            } else if (a.compare(QLatin1String("CLEARANCE"), Qt::CaseInsensitive) == 0) {
                if (!millimetres(clearanceMm)) {
                    ctx.info(QStringLiteral("IMPORTLIB: CLEARANCE takes a millimetre value"));
                    return Step::cancelled();
                }
                haveClearance = true;
                clearanceSource = QStringLiteral("CLEARANCE %1 mm from the command line")
                                      .arg(clearanceMm, 0, 'f', 4);
            } else if (a.compare(QLatin1String("MARGIN"), Qt::CaseInsensitive) == 0) {
                if (!millimetres(marginMm)) {
                    ctx.info(QStringLiteral("IMPORTLIB: MARGIN takes a millimetre value"));
                    return Step::cancelled();
                }
            } else if (a.compare(QLatin1String("HEIGHTTOL"), Qt::CaseInsensitive) == 0) {
                if (!millimetres(heightTolMm)) {
                    ctx.info(QStringLiteral("IMPORTLIB: HEIGHTTOL takes a millimetre value"));
                    return Step::cancelled();
                }
            } else if (source.isEmpty()) {
                source = a;
            } else if (destination.isEmpty()) {
                destination = a;
            } else {
                ctx.info(QStringLiteral("IMPORTLIB: unexpected '%1' — IMPORTLIB <archive.zip|"
                                        "dossier> [bibliothèque] [TOL <mm>] [CLEARANCE <mm>] "
                                        "[MARGIN <mm>]").arg(a));
                return Step::cancelled();
            }
        }
        if (source.isEmpty()) {
            ctx.info(QStringLiteral("IMPORTLIB: no source — IMPORTLIB <archive.zip|dossier> "
                                    "[bibliothèque]"));
            return Step::cancelled();
        }

        // ------------------------------------------------------------- 1. INVENTORY
        const io::Package package = io::openPackage(source);
        if (!package.ok) {
            ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(package.error));
            return Step::cancelled();
        }
        for (const QString& line : package.inventoryLines())
            ctx.info(line);
        for (const QString& w : package.warnings)
            ctx.info(QStringLiteral("  warning: %1").arg(w));

        // ---------------------------------------------------------------- 2. CHOICE
        const io::PackagePlan plan = io::planPackage(package);
        ctx.info(QStringLiteral("  priority: %1").arg(io::packagePriorityText()));
        for (const QString& note : plan.notes)
            ctx.info(QStringLiteral("  note: %1").arg(note));
        if (!plan.hasFootprintSource()) {
            ctx.info(QStringLiteral("IMPORTLIB: REFUSED — the package carries no footprint source "
                                    "this build reads (Altium .PcbLib/.IntLib, KiCad .kicad_mod); "
                                    "nothing was written"));
            return Step::cancelled();
        }

        std::vector<io::NativeFootprint> primaries;
        QString readError;
        for (const io::PackageFile& file : plan.primaryFootprints) {
            std::vector<io::NativeFootprint> part;
            if (!io::readFootprintSource(file.path, plan.primaryFootprint, part, &readError)) {
                ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(readError));
                return Step::cancelled();
            }
            for (io::NativeFootprint& f : part)
                primaries.push_back(std::move(f));
        }
        if (primaries.empty()) {
            ctx.info(QStringLiteral("IMPORTLIB: REFUSED — the chosen source holds no footprint"));
            return Step::cancelled();
        }
        {
            int pads = 0;
            for (const io::NativeFootprint& f : primaries)
                pads += f.pads;
            ctx.info(QStringLiteral("  source chosen: %1 — %2 footprint(s), %3 pad(s)")
                         .arg(io::packageFormatLabel(plan.primaryFootprint))
                         .arg(primaries.size())
                         .arg(pads));
            for (const io::NativeFootprint& f : primaries)
                ctx.info(QStringLiteral("    '%1': %2 pad(s), 3D reference %3")
                             .arg(f.name)
                             .arg(f.pads)
                             .arg(f.statedRef.stated()
                                      ? QStringLiteral("'%1'").arg(f.statedRef.path)
                                      : QStringLiteral("none")));
            for (const QString& note : primaries.front().notes)
                ctx.info(QStringLiteral("    note: %1").arg(note));
        }

        // The other format, read and COMPARED — never silently second.
        std::vector<io::NativeFootprint> twins;
        for (const io::PackageFile& file : plan.twinFootprints) {
            std::vector<io::NativeFootprint> part;
            if (!io::readFootprintSource(file.path, plan.twinFootprint, part, &readError)) {
                ctx.info(QStringLiteral("  note: the twin source could not be read (%1) — the "
                                        "entry is built from the primary alone")
                             .arg(readError));
                continue;
            }
            for (io::NativeFootprint& f : part)
                twins.push_back(std::move(f));
        }
        std::vector<io::FootprintComparison> comparisons;
        if (!twins.empty()) {
            ctx.info(QStringLiteral("  twin: %1 — %2 footprint(s); both formats are read and "
                                    "compared")
                         .arg(io::packageFormatLabel(plan.twinFootprint))
                         .arg(twins.size()));
            for (io::NativeFootprint& twin : twins) {
                const io::NativeFootprint* match = nullptr;
                for (const io::NativeFootprint& primary : primaries) {
                    if (primary.name.compare(twin.name, Qt::CaseInsensitive) == 0) {
                        match = &primary;
                        break;
                    }
                }
                if (!match)
                    match = &primaries.front();
                const io::FootprintComparison c =
                    io::compareFootprints(*match, twin, toleranceMm);
                comparisons.push_back(c);
                ctx.info(QStringLiteral("  compare '%1' (%2) vs '%3' (%4): %5 pad(s) vs %6, "
                                        "%7 designator(s) shared")
                             .arg(c.aName, c.aFormat, c.bName, c.bFormat)
                             .arg(c.aPads)
                             .arg(c.bPads)
                             .arg(c.shared));
                ctx.info(QStringLiteral("    max centre delta %1 mm, max size delta %2 mm "
                                        "(tolerance %3 mm) — %4")
                             .arg(c.maxCentreDeltaMm, 0, 'f', 4)
                             .arg(c.maxSizeDeltaMm, 0, 'f', 4)
                             .arg(c.toleranceMm, 0, 'f', 3)
                             .arg(c.verdict()));
                if (!c.onlyInA.isEmpty())
                    ctx.info(QStringLiteral("    only in %1: %2")
                                 .arg(c.aFormat, c.onlyInA.join(QStringLiteral(", "))));
                if (!c.onlyInB.isEmpty())
                    ctx.info(QStringLiteral("    only in %1: %2")
                                 .arg(c.bFormat, c.onlyInB.join(QStringLiteral(", "))));
                if (!c.worstPad.isEmpty() && !c.agree())
                    ctx.info(QStringLiteral("    worst pad '%1': %2 x %3 mm (%4) vs %5 x %6 mm "
                                            "(%7), centres %8 mm apart — the two formats disagree; "
                                            "the Altium one keeps the entry (the priority), and "
                                            "the divergence stays named here")
                                 .arg(c.worstPad)
                                 .arg(c.worstAWidth, 0, 'f', 3)
                                 .arg(c.worstAHeight, 0, 'f', 3)
                                 .arg(c.aFormat)
                                 .arg(c.worstBWidth, 0, 'f', 3)
                                 .arg(c.worstBHeight, 0, 'f', 3)
                                 .arg(c.bFormat)
                                 .arg(c.worstCentreMm, 0, 'f', 3));
            }
        }

        // ------------------------------------------------------------- the symbol
        std::vector<io::NativeSymbol> symbols;
        if (plan.symbol != io::PackageFormat::Other) {
            QStringList symbolNotes;
            for (const io::PackageFile& file : plan.symbols) {
                std::vector<io::NativeSymbol> part;
                if (!io::readSymbolSource(file.path, plan.symbol, part, &readError, &symbolNotes)) {
                    ctx.info(QStringLiteral("  note: the symbol library could not be read (%1) — "
                                            "the entry is built without a symbol")
                                 .arg(readError));
                    continue;
                }
                for (io::NativeSymbol& s : part)
                    symbols.push_back(std::move(s));
            }
            for (const io::NativeSymbol& s : symbols) {
                ctx.info(QStringLiteral("  symbol '%1': %2 pin(s), states footprint %3")
                             .arg(s.name)
                             .arg(s.pins.size())
                             .arg(s.footprint.isEmpty() ? QStringLiteral("none")
                                                        : QStringLiteral("'%1'").arg(s.footprint)));
            }
            for (const QString& note : symbolNotes)
                ctx.info(QStringLiteral("    note: %1").arg(note));
        }

        // ------------------------------------------------------------- the models
        std::vector<ModelBinding> bindings;
        bindings.reserve(primaries.size());
        for (const io::NativeFootprint& f : primaries) {
            bindings.push_back(bindModel(f, plan));
            const ModelBinding& b = bindings.back();
            if (!b.bytes.isEmpty()) {
                ctx.info(QStringLiteral("  3D body for '%1': '%2' (%3 byte(s)) — %4")
                             .arg(f.name, b.leaf)
                             .arg(b.bytes.size())
                             .arg(b.provenance));
            } else if (!b.note.isEmpty()) {
                ctx.info(QStringLiteral("  3D body for '%1': none — %2").arg(f.name, b.note));
            }
        }

        const QString primaryName = primaries.front().name;
        const QString symbolName = symbols.empty() ? QString() : symbols.front().name;

        if (destination.isEmpty()) {
            ctx.info(QStringLiteral("IMPORTLIB: no destination — nothing was written (name a "
                                    "library folder to import)"));
            const ModelBinding& b = bindings.front();
            for (const QString& line :
                 {entryStateLine(primaryName, !symbols.empty(), !b.bytes.isEmpty(),
                                 !plan.pdfs.empty())})
                ctx.info(line);
            return Step::done();
        }

        // ----------------------------------------------------------------- 3. ENTRY
        if (!QDir().mkpath(destination)) {
            ctx.info(QStringLiteral("IMPORTLIB: cannot create the folder %1").arg(destination));
            return Step::cancelled();
        }
        QStringList writtenFiles;
        QStringList writtenFootprints;
        QStringList entryErrors;
        QString model3dName;
        QString modelRelPath;

        // The body is written ONCE, under a name the footprint's reference uses.
        const auto writeBody = [&](const ModelBinding& b) -> QString {
            if (b.bytes.isEmpty())
                return QString();
            const QString folder3d = QDir(destination).filePath(QStringLiteral("3d"));
            if (!QDir().mkpath(folder3d)) {
                entryErrors << QStringLiteral("cannot create the folder %1").arg(folder3d);
                return QString();
            }
            const QString target = QDir(folder3d).filePath(b.leaf);
            QFile out(target);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                entryErrors << QStringLiteral("cannot write %1").arg(target);
                return QString();
            }
            out.write(b.bytes);
            out.close();
            writtenFiles << target;
            // Relative to the .vkd (which lives in `<library>/footprints/`), so
            // the body one folder up resolves — pcb/FootprintLib.h's rule.
            return QStringLiteral("../3d/%1").arg(b.leaf);
        };

        for (size_t i = 0; i < primaries.size(); ++i) {
            io::NativeFootprint& f = primaries[i];
            ModelBinding binding = bindings[i];
            const QString bodyPath = writeBody(binding);
            pcb::FootprintModelRef ref = binding.ref;
            if (!bodyPath.isEmpty()) {
                ref.path = bodyPath;
                ref.embedded = true;
            } else if (ref.stated()) {
                // Stated but not carried: keep the reference BY NAME (never a
                // path to nothing) and say it does not resolve here.
                ref.embedded = false;
            }
            io::NativeFootprintWrite w;
            QString writeError;
            if (!io::writeFootprintDocument(f, destination, ref, &w, &writeError)) {
                ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(writeError));
                return Step::cancelled();
            }
            writtenFiles << w.path;
            writtenFootprints << w.name;
            if (!bodyPath.isEmpty() && model3dName.isEmpty()) {
                model3dName = QFileInfo(binding.leaf).completeBaseName();
                modelRelPath = bodyPath;
            }
            ctx.info(QStringLiteral("  wrote %1 — %2 entity/ies, %3 pad(s)%4")
                         .arg(QFileInfo(w.path).fileName())
                         .arg(w.entities)
                         .arg(w.pads)
                         .arg(w.modelRef.isEmpty()
                                  ? QString()
                                  : QStringLiteral(", 3D reference '%1'").arg(w.modelRef)));

            const QString trioSymbol = (i == 0) ? symbolName : QString();
            const QString trioModel = (i == 0) ? model3dName : QString();
            const QJsonObject fEntry = io::footprintIndexEntry(
                w.path, QStringLiteral("footprints/%1").arg(QFileInfo(w.path).fileName()),
                w.name, trioSymbol, trioModel, &writeError);
            if (fEntry.isEmpty()) {
                ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(writeError));
                return Step::cancelled();
            }
            QJsonObject trio{
                {QStringLiteral("component"), w.name},
                {QStringLiteral("symbol"), trioSymbol},
                {QStringLiteral("footprint"), w.name},
                {QStringLiteral("model3d"), trioModel},
            };
            // The symbol entry is merged below, once, when there is one.
            QJsonObject symbolEntry;
            if (i == 0 && !symbols.empty()) {
                io::NativeSymbolWrite sw;
                if (!io::writeSymbolDocument(symbols.front(), destination, &sw, &writeError)) {
                    ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(writeError));
                    return Step::cancelled();
                }
                writtenFiles << sw.path;
                ctx.info(QStringLiteral("  wrote %1 — %2 entity/ies, %3 pin(s), digest %4")
                             .arg(QFileInfo(sw.path).fileName())
                             .arg(sw.entities)
                             .arg(sw.pins)
                             .arg(sw.pinDigest.left(12)));
                symbolEntry = io::symbolIndexEntry(
                    sw.path, QStringLiteral("symbols/%1").arg(QFileInfo(sw.path).fileName()),
                    symbols.front(), w.name, &writeError);
                if (symbolEntry.isEmpty()) {
                    ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(writeError));
                    return Step::cancelled();
                }
            }
            if (!io::mergeLibraryIndex(destination, fEntry, symbolEntry, trio, &writeError)) {
                ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(writeError));
                return Step::cancelled();
            }
        }
        // Any symbol the library did not take through the loop above (a package
        // with a second symbol, or no footprint loop at all) is written here.
        for (size_t i = 1; i < symbols.size(); ++i) {
            io::NativeSymbolWrite sw;
            QString writeError;
            if (!io::writeSymbolDocument(symbols[i], destination, &sw, &writeError)) {
                ctx.info(QStringLiteral("IMPORTLIB: REFUSED — %1").arg(writeError));
                return Step::cancelled();
            }
            writtenFiles << sw.path;
            ctx.info(QStringLiteral("  wrote %1 — %2 pin(s)")
                         .arg(QFileInfo(sw.path).fileName())
                         .arg(sw.pins));
        }

        // The twin footprint becomes a native document of its own when its NAME
        // differs; with the same name, writing it would overwrite the primary —
        // compared is what it was for.
        int twinWritten = 0;
        for (io::NativeFootprint& twin : twins) {
            bool collides = false;
            for (const QString& name : writtenFootprints)
                if (name.compare(twin.name, Qt::CaseInsensitive) == 0)
                    collides = true;
            if (collides) {
                ctx.info(QStringLiteral("  twin '%1' carries the same name as the primary — "
                                        "compared, not written").arg(twin.name));
                continue;
            }
            ModelBinding binding = bindModel(twin, plan);
            const QString bodyPath = writeBody(binding);
            pcb::FootprintModelRef ref = binding.ref;
            if (!bodyPath.isEmpty()) {
                ref.path = bodyPath;
                ref.embedded = true;
            }
            io::NativeFootprintWrite w;
            QString writeError;
            if (!io::writeFootprintDocument(twin, destination, ref, &w, &writeError)) {
                ctx.info(QStringLiteral("  note: the twin '%1' was compared but not written (%2)")
                             .arg(twin.name, writeError));
                continue;
            }
            writtenFiles << w.path;
            ++twinWritten;
            const QJsonObject fEntry = io::footprintIndexEntry(
                w.path, QStringLiteral("footprints/%1").arg(QFileInfo(w.path).fileName()),
                w.name, QString(), QString(), &writeError);
            if (!fEntry.isEmpty())
                io::mergeLibraryIndex(destination, fEntry, QJsonObject(), QJsonObject(),
                                      &writeError);
            ctx.info(QStringLiteral("  wrote the twin %1 — %2 pad(s) (%3)")
                         .arg(QFileInfo(w.path).fileName())
                         .arg(w.pads)
                         .arg(twin.sourceFormat));
        }

        // ------------------------------------------------------------ the naming
        ctx.info(entryStateLine(primaryName, !symbols.empty(), !model3dName.isEmpty(),
                                !plan.pdfs.empty()));
        if (!symbols.empty()) {
            const QString stated = symbols.front().footprint.trimmed();
            if (!stated.isEmpty() && stated.compare(primaryName, Qt::CaseInsensitive) != 0) {
                ctx.info(QStringLiteral("  note: the symbol states the footprint '%1' while the "
                                        "entry holds '%2' — the trio index states the one this "
                                        "library holds, and the mismatch stays named")
                             .arg(stated, primaryName));
            }
        }

        // ------------------------------------------------------------- 4. CONTROL
        const pcb::FootprintLibrary lib =
            pcb::scanFootprintLibrary({destination});
        for (const QString& w : lib.warnings)
            ctx.info(QStringLiteral("  library warning: %1").arg(w));
        for (const QString& name : writtenFootprints) {
            const pcb::FootprintEntry* entry = pcb::findFootprint(lib, name);
            if (!entry) {
                ctx.info(QStringLiteral("IMPORTLIB: '%1' did not come back through the library "
                                        "scan of %2").arg(name, destination));
                return Step::cancelled();
            }
            if (!modelRelPath.isEmpty() && entry->name == primaryName) {
                const QString expected = modelRelPath;
                if (entry->model.path != expected) {
                    ctx.info(QStringLiteral("IMPORTLIB: '%1' reads back with the 3D reference "
                                            "'%2' where '%3' was written")
                                 .arg(name, entry->model.path, expected));
                    return Step::cancelled();
                }
            }
        }
        // The SYMBOL half of the trio, through its own reader: the index file
        // path must resolve for sch/SymbolLib.h too, not only for the writer.
        if (!symbols.empty()) {
            const sch::SymbolLibrary symbolLib = sch::scanSymbolLibrary({destination});
            for (const QString& w : symbolLib.warnings)
                ctx.info(QStringLiteral("  symbol library warning: %1").arg(w));
            const sch::SymbolEntry* entry = sch::findSymbol(symbolLib, symbolName);
            if (!entry) {
                ctx.info(QStringLiteral("IMPORTLIB: the symbol '%1' did not come back through "
                                        "the symbol library scan of %2")
                             .arg(symbolName, destination));
                return Step::cancelled();
            }
            ctx.info(QStringLiteral("  trio: footprint '%1' <-> symbol '%2' (the index entry "
                                    "reads back through both library readers)")
                         .arg(primaryName, entry->name));
        }

        // The clearance FOOTCHECK judges with, resolved exactly as the FOOTCHECK
        // command resolves it (the board's own chain, else the written default).
        if (!haveClearance) {
            const QJsonObject design = ctx.doc().pcbDesign();
            if (!design.isEmpty()) {
                pcb::NetClassSet classes;
                pcb::RuleLibrary rules;
                pcb::ClearanceMatrix matrix;
                pcb::pcbDesignFromJson(design, classes, rules, matrix);
                const pcb::ClearanceRequirement req = pcb::requiredClearance(
                    classes, rules, matrix, QStringLiteral("IMPORTLIB.1"),
                    QStringLiteral("pad"), QStringLiteral("IMPORTLIB.2"),
                    QStringLiteral("pad"), 1);
                if (req.answered) {
                    haveClearance = true;
                    clearanceMm = req.mm;
                    if (req.rule.isEmpty())
                        clearanceSource = QStringLiteral("from the clearance matrix (%1)")
                                              .arg(req.pair);
                    else if (req.ruleSet.isEmpty())
                        clearanceSource = QStringLiteral("by rule '%1' (%2)")
                                              .arg(req.rule, req.pair);
                    else
                        clearanceSource = QStringLiteral("by rule '%1' of set '%2' (%3)")
                                              .arg(req.rule, req.ruleSet, req.pair);
                }
            }
        }
        if (!haveClearance) {
            haveClearance = true;
            clearanceMm = 0.254;
            clearanceSource = QStringLiteral(
                "no Clearance rule in this session: the Altium default 10 mil");
        }
        pcb::FootcheckOptions options;
        options.haveClearance = haveClearance;
        options.clearanceMm = clearanceMm;
        options.clearanceSource = clearanceSource;
        options.holeMarginMm = marginMm;

        std::vector<pcb::FootcheckReport> reports;
        for (const QString& name : writtenFootprints) {
            const pcb::FootprintEntry* entry = pcb::findFootprint(lib, name);
            if (!entry)
                continue;
            const pcb::FootprintDefinition def = pcb::loadFootprint(*entry);
            pcb::FootcheckModel model;
            model.toleranceMm = heightTolMm;
            if (def.ok) {
                const pcb::FootprintModelReport m =
                    pcb::loadFootprintModel(nullptr, def.entry, heightTolMm);
                model.path = m.path;
                if (m.ok) {
                    model.state = pcb::FootcheckModel::State::Measured;
                    model.heightMm = m.modelHeightMm;
                } else if (m.stated) {
                    model.state = pcb::FootcheckModel::State::Failed;
                    model.error = m.error;
                }
            }
            reports.push_back(pcb::checkFootprint(def, options, model));
        }
        ctx.info(QStringLiteral("  FOOTCHECK on what was imported (a failure is reported, never "
                                "repaired):"));
        for (const pcb::FootcheckReport& r : reports) {
            for (const QString& line : pcb::footcheckToText(r).split(QLatin1Char('\n')))
                ctx.info(QStringLiteral("  %1").arg(line));
        }
        ctx.info(pcb::footcheckAggregateText(reports));

        ctx.info(QStringLiteral("IMPORTLIB: '%1' imported into %2 — %3 file(s) written, %4 "
                                "footprint(s), %5 symbol(s), %6 twin footprint(s)")
                     .arg(package.source, destination)
                     .arg(writtenFiles.size())
                     .arg(writtenFootprints.size())
                     .arg(symbols.size())
                     .arg(twinWritten));
        return Step::done();
    }
};

template <typename T>
std::unique_ptr<Command> makeImportLib()
{
    return std::make_unique<T>();
}

} // namespace

void registerImportLibCommands(CommandProcessor& p)
{
    p.registerCommand(&makeImportLib<ImportLibCommand>);
}

} // namespace viki
