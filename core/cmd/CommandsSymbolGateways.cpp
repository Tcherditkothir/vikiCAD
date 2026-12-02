#include "CommandProcessor.h"

#include <QDir>
#include <QFileInfo>
#include <QStringList>

#include "io/NativeStore.h"
#include "io/SymbolBridge.h"
#include "io/altium/SchLibIo.h"
#include "io/kicad/KicadSymIo.h"
#include "pcb/FootprintLib.h"
#include "sch/SymbolLib.h"

// LIB-4b — THE SYMBOL LIBRARY GATEWAYS, both directions, one CommandProcessor.
//
//   IMPORTSCHLIB <f.SchLib> [<out.vkd>|dossier]     Altium symbol library IN
//   IMPORTKICADSYM <f.kicad_sym> [<out.vkd>|dossier] KiCad symbol library IN
//   EXPORTSCHLIB <out.SchLib|dossier> [name ...]     Altium symbol library OUT
//   EXPORTKICADSYM <out.kicad_sym|dossier> [name ...] KiCad symbol library OUT
//
// The exact mirror of what LIB-3/LIB-4 do for a footprint (cmd/CommandsFootprint.cpp):
// read a foreign library into the native model, write the native library out in
// the foreign format, and REFUSE BY NAME rather than produce a half symbol.
//
// THE ROUND TRIP IS CHECKED IN THE COMMAND, not only in the tests, because a
// gateway that silently loses a pin is worse than no gateway: every import
// re-reads the `.vkd` it just wrote and compares the pin table; every export
// re-reads the bytes it just built and compares the pin table against the
// native block it came from. A mismatch refuses the whole operation.
namespace viki {
namespace {

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

// Writes one native symbol library document (one block per file, the shape
// `share/symbols/*.vkd` has) and re-reads it. Returns the pin digest read back,
// or an empty string with `error` set.
QString saveSymbolDocument(CommandContext& ctx, const io::NativeSymbol& sym,
                           const QString& folder, const QString& label)
{
    BlockDef block;
    const io::SymbolBridgeResult bridged = io::buildSymbolBlock(sym, block);
    if (!bridged.ok) {
        ctx.info(QStringLiteral("%1: REFUSED — %2").arg(label, bridged.error));
        return {};
    }
    for (const QString& n : bridged.notes)
        ctx.info(QStringLiteral("  note: %1").arg(n));

    const QString out = QDir(folder).filePath(io::symbolFileStem(sym.name) + QStringLiteral(".vkd"));
    if (!QDir().mkpath(folder)) {
        ctx.info(QStringLiteral("%1: cannot create the folder %2").arg(label, folder));
        return {};
    }
    Document doc;
    BlockDef* def = doc.createBlock(block.name, block.basePoint);
    def->entities = std::move(block.entities);
    def->meta = block.meta;
    QString saveError;
    if (!NativeStore::save(doc, out, saveError)) {
        ctx.info(QStringLiteral("%1: cannot write %2: %3").arg(label, out, saveError));
        return {};
    }
    std::unique_ptr<Document> back = NativeStore::load(out, saveError);
    const BlockDef* reread = back ? back->blockByName(sym.name) : nullptr;
    if (!reread) {
        ctx.info(QStringLiteral("%1: %2 does not read back with a block '%3' (%4)")
                     .arg(label, out, sym.name, saveError));
        return {};
    }
    io::NativeSymbol check;
    const io::SymbolBridgeResult back2 = io::symbolFromBlock(*reread, check);
    if (!back2.ok) {
        ctx.info(QStringLiteral("%1: %2 — %3").arg(label, out, back2.error));
        return {};
    }
    const QString before = io::nativePinTableDigest(sym.pins);
    const QString after = io::nativePinTableDigest(check.pins);
    if (before != after) {
        ctx.info(QStringLiteral("%1: %2 does not carry the same %3 pin(s) after the .vkd write "
                                "(%4 vs %5)")
                     .arg(label, out)
                     .arg(sym.pins.size())
                     .arg(before.left(12), after.left(12)));
        return {};
    }
    ctx.info(QStringLiteral("  wrote %1 — %2 entity/ies, %3 pin(s), digest %4 (same before and "
                            "after the write)")
                 .arg(out)
                 .arg(reread->entities.size())
                 .arg(check.pins.size())
                 .arg(after.left(12)));
    return after;
}

// One block of the native symbol library, read into the neutral picture.
bool nativeFromLibrary(CommandContext& ctx, const sch::SymbolEntry& entry, io::NativeSymbol& out)
{
    const sch::SymbolDefinition def = sch::loadSymbol(entry);
    if (!def.ok) {
        ctx.info(QStringLiteral("REFUSED — %1").arg(def.error));
        return false;
    }
    const BlockDef* block = def.document ? def.document->blockByName(entry.name) : nullptr;
    if (!block) {
        ctx.info(QStringLiteral("REFUSED — %1 holds no block '%2'").arg(entry.file, entry.name));
        return false;
    }
    const io::SymbolBridgeResult r = io::symbolFromBlock(*block, out);
    if (!r.ok) {
        ctx.info(QStringLiteral("REFUSED — %1").arg(r.error));
        return false;
    }
    for (const QString& n : r.notes)
        ctx.info(QStringLiteral("  note: %1").arg(n));
    if (out.footprint.isEmpty())
        out.footprint = entry.footprint;
    return true;
}

// ---------------------------------------------------------------------------
class ImportSchLibCommand : public Command {
public:
    const char* name() const override { return "IMPORTSCHLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Altium symbol library (.SchLib), then optionally the "
                                         "folder to write native .vkd documents into:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList parts;
        if (v.kind == InputValue::Kind::Text)
            parts = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        if (parts.isEmpty()) {
            ctx.info(QStringLiteral("IMPORTSCHLIB: no file — IMPORTSCHLIB <f.SchLib> [out.vkd|"
                                    "dossier]"));
            return Step::cancelled();
        }
        const QString file = parts.takeFirst();
        QString out = parts.isEmpty() ? QString() : parts.takeFirst();
        // A folder is what a library is; a file name means "the first symbol
        // only", which is a convenience for a one-symbol archive.
        const bool singleFile = out.endsWith(QLatin1String(".vkd"), Qt::CaseInsensitive);

        const altium::SchLibReadResult r = altium::readSchLib(file);
        if (!r.ok) {
            ctx.info(QStringLiteral("IMPORTSCHLIB: REFUSED — %1").arg(r.error));
            return Step::cancelled();
        }
        for (const QString& line : altium::schLibSummary(r).split(QLatin1Char('\n')))
            ctx.info(line);

        int written = 0;
        const pcb::FootprintLibrary fpLib = pcb::scanFootprintLibrary();
        for (const altium::SchLibSymbol& s : r.lib.symbols) {
            // Pin table of the FILE, then the native picture, then the block.
            const io::NativeSymbol native = io::nativeFromSchLib(s);
            const QString filePins = io::nativePinTableDigest(native.pins);
            ctx.info(QStringLiteral("  %1: %2 pin(s), %3 shape(s), footprint '%4', pins digest %5")
                         .arg(s.name)
                         .arg(s.pins.size())
                         .arg(s.shapes.size())
                         .arg(s.footprint.isEmpty() ? QStringLiteral("(none)") : s.footprint)
                         .arg(filePins.left(12)));
            if (!s.footprint.isEmpty()) {
                const bool inLibrary = pcb::findFootprint(fpLib, s.footprint) != nullptr;
                ctx.info(QStringLiteral("    trio: footprint '%1' %2 the footprint library")
                             .arg(s.footprint,
                                  inLibrary ? QStringLiteral("IS in") : QStringLiteral("is not yet in")));
            }
            if (out.isEmpty())
                continue;
            const QString folder = singleFile ? QFileInfo(out).absolutePath() : out;
            if (!singleFile && written > 0) {
                ctx.info(QStringLiteral("IMPORTSCHLIB: one .vkd holds one symbol — name a folder "
                                        "to write the %1 symbols")
                             .arg(r.lib.symbols.size()));
                return Step::cancelled();
            }
            const QString digest = saveSymbolDocument(ctx, native, folder, QStringLiteral("IMPORTSCHLIB"));
            if (digest.isEmpty())
                return Step::cancelled();
            if (digest != filePins) {
                ctx.info(QStringLiteral("IMPORTSCHLIB: '%1': the native block does not state the "
                                        "same pins as the file (%2 vs %3)")
                             .arg(s.name, digest.left(12), filePins.left(12)));
                return Step::cancelled();
            }
            ++written;
        }
        if (!out.isEmpty())
            ctx.info(QStringLiteral("IMPORTSCHLIB: %1 symbol(s) written to %2, pin tables identical "
                                    "before and after")
                         .arg(written)
                         .arg(singleFile ? QFileInfo(out).absolutePath() : out));
        return Step::done();
    }
};

// ---------------------------------------------------------------------------
class ImportKicadSymCommand : public Command {
public:
    const char* name() const override { return "IMPORTKICADSYM"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("KiCad symbol library (.kicad_sym), then optionally the "
                                         "folder to write native .vkd documents into:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList parts;
        if (v.kind == InputValue::Kind::Text)
            parts = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        if (parts.isEmpty()) {
            ctx.info(QStringLiteral("IMPORTKICADSYM: no file — IMPORTKICADSYM <f.kicad_sym> "
                                    "[dossier]"));
            return Step::cancelled();
        }
        const QString file = parts.takeFirst();
        const QString out = parts.isEmpty() ? QString() : parts.takeFirst();
        const bool singleFile = out.endsWith(QLatin1String(".vkd"), Qt::CaseInsensitive);

        const KicadSymReadResult r = readKicadSym(file);
        if (!r.ok) {
            ctx.info(QStringLiteral("IMPORTKICADSYM: REFUSED — %1").arg(r.error));
            return Step::cancelled();
        }
        for (const QString& line : kicadSymSummary(r).split(QLatin1Char('\n')))
            ctx.info(line);

        int written = 0;
        const pcb::FootprintLibrary fpLib = pcb::scanFootprintLibrary();
        for (const KicadSymSymbol& s : r.lib.symbols) {
            const io::NativeSymbol native = io::nativeFromKicadSym(s);
            const QString filePins = io::nativePinTableDigest(native.pins);
            ctx.info(QStringLiteral("  %1: %2 pin(s), %3 shape(s), footprint '%4', pins digest %5")
                         .arg(s.name)
                         .arg(s.pins.size())
                         .arg(s.shapes.size())
                         .arg(native.footprint.isEmpty() ? QStringLiteral("(none)")
                                                         : native.footprint)
                         .arg(filePins.left(12)));
            for (const QString& n : native.notes)
                ctx.info(QStringLiteral("    note: %1").arg(n));
            if (!native.footprint.isEmpty()) {
                const bool inLibrary = pcb::findFootprint(fpLib, native.footprint) != nullptr;
                ctx.info(QStringLiteral("    trio: footprint '%1' %2 the footprint library")
                             .arg(native.footprint,
                                  inLibrary ? QStringLiteral("IS in")
                                            : QStringLiteral("is not yet in")));
            }
            if (out.isEmpty())
                continue;
            if (!singleFile && written > 0) {
                ctx.info(QStringLiteral("IMPORTKICADSYM: one .vkd holds one symbol — name a "
                                        "folder to write the %1 symbols")
                             .arg(r.lib.symbols.size()));
                return Step::cancelled();
            }
            const QString folder = singleFile ? QFileInfo(out).absolutePath() : out;
            const QString digest =
                saveSymbolDocument(ctx, native, folder, QStringLiteral("IMPORTKICADSYM"));
            if (digest.isEmpty())
                return Step::cancelled();
            if (digest != filePins) {
                ctx.info(QStringLiteral("IMPORTKICADSYM: '%1': the native block does not state the "
                                        "same pins as the file (%2 vs %3)")
                             .arg(s.name, digest.left(12), filePins.left(12)));
                return Step::cancelled();
            }
            ++written;
        }
        if (!out.isEmpty())
            ctx.info(QStringLiteral("IMPORTKICADSYM: %1 symbol(s) written to %2, pin tables "
                                    "identical before and after")
                         .arg(written)
                         .arg(singleFile ? QFileInfo(out).absolutePath() : out));
        return Step::done();
    }
};

// ---------------------------------------------------------------------------
class ExportSchLibCommand : public Command {
public:
    const char* name() const override { return "EXPORTSCHLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Destination (.SchLib file or a folder), then optional "
                                         "symbol names (SYMBLIB lists them):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList parts;
        if (v.kind == InputValue::Kind::Text)
            parts = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        if (parts.isEmpty()) {
            ctx.info(QStringLiteral("EXPORTSCHLIB: no destination — EXPORTSCHLIB <out.SchLib|"
                                    "dossier> [name ...]"));
            return Step::cancelled();
        }
        const QString destination = parts.takeFirst();
        const bool oneFile = destination.endsWith(QLatin1String(".SchLib"), Qt::CaseInsensitive);

        const sch::SymbolLibrary lib = sch::scanSymbolLibrary();
        std::vector<const sch::SymbolEntry*> chosen;
        if (parts.isEmpty()) {
            for (const sch::SymbolEntry& e : lib.entries)
                chosen.push_back(&e);
        } else {
            for (const QString& want : parts) {
                const sch::SymbolEntry* e = sch::findSymbol(lib, want);
                if (!e) {
                    ctx.info(QStringLiteral("EXPORTSCHLIB: no symbol '%1' (library: %2)")
                                 .arg(want, lib.entries.empty() ? QStringLiteral("empty")
                                                                : [&lib] {
                                       QStringList n;
                                       for (const sch::SymbolEntry& x : lib.entries)
                                           n << x.name;
                                       return n.join(QLatin1Char(' '));
                                   }()));
                    return Step::cancelled();
                }
                chosen.push_back(e);
            }
        }
        if (chosen.empty()) {
            ctx.info(QStringLiteral("EXPORTSCHLIB: the symbol library is empty (%1) — nothing to "
                                    "write").arg(lib.roots.join(QLatin1Char(' '))));
            return Step::cancelled();
        }

        // Every symbol is converted BEFORE anything is written: an export either
        // states each symbol it was asked for, or writes nothing at all.
        std::vector<altium::SchLibSymbol> out;
        std::vector<QString> nativeDigests;
        for (const sch::SymbolEntry* entry : chosen) {
            io::NativeSymbol native;
            if (!nativeFromLibrary(ctx, *entry, native))
                return Step::cancelled();
            const altium::SchLibSymbol fileSchema = io::schLibFromNative(native);
            // The pin table must survive the two translations (native block →
            // file vocabulary → native), or the export would state a pin the
            // document does not have.
            const io::NativeSymbol backCheck = io::nativeFromSchLib(fileSchema);
            const QString before = io::nativePinTableDigest(native.pins);
            const QString after = io::nativePinTableDigest(backCheck.pins);
            if (before != after) {
                ctx.info(QStringLiteral("EXPORTSCHLIB: REFUSED — '%1': the pin table does not "
                                        "survive the translation (%2 vs %3)")
                             .arg(entry->name, before.left(12), after.left(12)));
                return Step::cancelled();
            }
            nativeDigests.push_back(before);
            out.push_back(fileSchema);
            ctx.info(QStringLiteral("  %1: %2 pin(s), %3 shape(s), footprint '%4', pins digest %5")
                         .arg(entry->name)
                         .arg(fileSchema.pins.size())
                         .arg(fileSchema.shapes.size())
                         .arg(fileSchema.footprint.isEmpty() ? QStringLiteral("(none)")
                                                             : fileSchema.footprint)
                         .arg(before.left(12)));
        }

        if (oneFile) {
            // A library file's own folder may not exist yet; creating it is
            // part of "write this file" elsewhere in this family (IMPORTKICADMOD
            // does the same), so the gateway does not fail on a missing parent.
            if (!QDir().mkpath(QFileInfo(destination).absolutePath())) {
                ctx.info(QStringLiteral("EXPORTSCHLIB: cannot create the folder of %1")
                             .arg(destination));
                return Step::cancelled();
            }
            const altium::SchLibWriteReport r = altium::writeSchLib(destination, out);
            if (!r.ok) {
                ctx.info(QStringLiteral("EXPORTSCHLIB: REFUSED — %1").arg(r.error));
                return Step::cancelled();
            }
            for (const QString& n : r.notes)
                ctx.info(QStringLiteral("  note: %1").arg(n));
            const QString verdict = r.verified ? QStringLiteral(", read back identical, byte fixed "
                                                               "point")
                                               : QStringLiteral(", NOT verified");
            ctx.info(QStringLiteral("EXPORTSCHLIB: %1 — %2 symbol(s), %3 pin(s), %4 shape(s), %5 "
                                    "byte(s)%6")
                         .arg(destination)
                         .arg(r.symbols)
                         .arg(r.pins)
                         .arg(r.shapes)
                         .arg(r.bytes)
                         .arg(verdict));
            return r.verified ? Step::done() : Step::cancelled();
        }

        if (!QDir().mkpath(destination)) {
            ctx.info(QStringLiteral("EXPORTSCHLIB: cannot create the folder %1").arg(destination));
            return Step::cancelled();
        }
        bool allOk = true;
        for (size_t k = 0; k < out.size(); ++k) {
            const QString path = QDir(destination).filePath(
                io::symbolFileStem(out[k].name) + QStringLiteral(".SchLib"));
            const altium::SchLibWriteReport r = altium::writeSchLib(path, {out[k]});
            if (!r.ok) {
                ctx.info(QStringLiteral("EXPORTSCHLIB: REFUSED — %1").arg(r.error));
                allOk = false;
                continue;
            }
            ctx.info(QStringLiteral("  %1 — %2 pin(s), %3 byte(s)%4")
                         .arg(path)
                         .arg(r.pins)
                         .arg(r.bytes)
                         .arg(r.verified ? QStringLiteral(", read back identical, byte fixed point")
                                         : QStringLiteral(", NOT verified")));
            allOk = allOk && r.verified;
        }
        return allOk ? Step::done() : Step::cancelled();
    }
};

// ---------------------------------------------------------------------------
class ExportKicadSymCommand : public Command {
public:
    const char* name() const override { return "EXPORTKICADSYM"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Destination (.kicad_sym file or a folder), then optional "
                                         "symbol names (SYMBLIB lists them):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList parts;
        if (v.kind == InputValue::Kind::Text)
            parts = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        if (parts.isEmpty()) {
            ctx.info(QStringLiteral("EXPORTKICADSYM: no destination — EXPORTKICADSYM "
                                    "<out.kicad_sym|dossier> [name ...]"));
            return Step::cancelled();
        }
        const QString destination = parts.takeFirst();
        const bool oneFile = destination.endsWith(QLatin1String(".kicad_sym"), Qt::CaseInsensitive);

        const sch::SymbolLibrary lib = sch::scanSymbolLibrary();
        std::vector<const sch::SymbolEntry*> chosen;
        if (parts.isEmpty()) {
            for (const sch::SymbolEntry& e : lib.entries)
                chosen.push_back(&e);
        } else {
            for (const QString& want : parts) {
                const sch::SymbolEntry* e = sch::findSymbol(lib, want);
                if (!e) {
                    ctx.info(QStringLiteral("EXPORTKICADSYM: no symbol '%1' (library: %2)")
                                 .arg(want, lib.entries.empty() ? QStringLiteral("empty")
                                                                : [&lib] {
                                       QStringList n;
                                       for (const sch::SymbolEntry& x : lib.entries)
                                           n << x.name;
                                       return n.join(QLatin1Char(' '));
                                   }()));
                    return Step::cancelled();
                }
                chosen.push_back(e);
            }
        }
        if (chosen.empty()) {
            ctx.info(QStringLiteral("EXPORTKICADSYM: the symbol library is empty (%1) — nothing to "
                                    "write").arg(lib.roots.join(QLatin1Char(' '))));
            return Step::cancelled();
        }

        std::vector<KicadSymSymbol> out;
        for (const sch::SymbolEntry* entry : chosen) {
            io::NativeSymbol native;
            if (!nativeFromLibrary(ctx, *entry, native))
                return Step::cancelled();
            const KicadSymSymbol fileSchema = io::kicadSymFromNative(native);
            const io::NativeSymbol backCheck = io::nativeFromKicadSym(fileSchema);
            const QString before = io::nativePinTableDigest(native.pins);
            const QString after = io::nativePinTableDigest(backCheck.pins);
            if (before != after) {
                ctx.info(QStringLiteral("EXPORTKICADSYM: REFUSED — '%1': the pin table does not "
                                        "survive the translation (%2 vs %3)")
                             .arg(entry->name, before.left(12), after.left(12)));
                return Step::cancelled();
            }
            out.push_back(fileSchema);
            ctx.info(QStringLiteral("  %1: %2 pin(s), %3 shape(s), footprint '%4', pins digest %5")
                         .arg(entry->name)
                         .arg(fileSchema.pins.size())
                         .arg(fileSchema.shapes.size())
                         .arg(native.footprint.isEmpty() ? QStringLiteral("(none)")
                                                         : native.footprint)
                         .arg(before.left(12)));
        }

        if (oneFile || !oneFile) {
            // A `.kicad_sym` is a LIBRARY: one file always holds them all, and a
            // folder means one file per symbol (which is what SnapEDA ships).
            if (oneFile) {
                if (!QDir().mkpath(QFileInfo(destination).absolutePath())) {
                    ctx.info(QStringLiteral("EXPORTKICADSYM: cannot create the folder of %1")
                                 .arg(destination));
                    return Step::cancelled();
                }
                const KicadSymWriteReport r = writeKicadSym(destination, out);
                if (!r.ok) {
                    ctx.info(QStringLiteral("EXPORTKICADSYM: REFUSED — %1").arg(r.error));
                    return Step::cancelled();
                }
                for (const QString& n : r.notes)
                    ctx.info(QStringLiteral("  note: %1").arg(n));
                const QString verdict = r.verified
                                            ? QStringLiteral(", read back identical, byte fixed point")
                                            : QStringLiteral(", NOT verified");
                ctx.info(QStringLiteral("EXPORTKICADSYM: %1 — %2 symbol(s), %3 pin(s), %4 shape(s), "
                                        "%5 byte(s)%6")
                             .arg(destination)
                             .arg(r.symbols)
                             .arg(r.pins)
                             .arg(r.shapes)
                             .arg(r.bytes)
                             .arg(verdict));
                return r.verified ? Step::done() : Step::cancelled();
            }
            if (!QDir().mkpath(destination)) {
                ctx.info(
                    QStringLiteral("EXPORTKICADSYM: cannot create the folder %1").arg(destination));
                return Step::cancelled();
            }
            bool allOk = true;
            for (const KicadSymSymbol& s : out) {
                const QString path = QDir(destination).filePath(
                    io::symbolFileStem(s.name) + QStringLiteral(".kicad_sym"));
                const KicadSymWriteReport r = writeKicadSym(path, {s});
                if (!r.ok) {
                    ctx.info(QStringLiteral("EXPORTKICADSYM: REFUSED — %1").arg(r.error));
                    allOk = false;
                    continue;
                }
                ctx.info(QStringLiteral("  %1 — %2 pin(s), %3 byte(s)%4")
                             .arg(path)
                             .arg(r.pins)
                             .arg(r.bytes)
                             .arg(r.verified
                                      ? QStringLiteral(", read back identical, byte fixed point")
                                      : QStringLiteral(", NOT verified")));
                allOk = allOk && r.verified;
            }
            return allOk ? Step::done() : Step::cancelled();
        }
        return Step::cancelled();
    }
};

template <typename T>
std::unique_ptr<Command> makeCmd()
{
    return std::make_unique<T>();
}

} // namespace

void registerSymbolGatewayCommands(CommandProcessor& p)
{
    p.registerCommand(&makeCmd<ImportSchLibCommand>);
    p.registerCommand(&makeCmd<ImportKicadSymCommand>);
    p.registerCommand(&makeCmd<ExportSchLibCommand>);
    p.registerCommand(&makeCmd<ExportKicadSymCommand>);
}

} // namespace viki
