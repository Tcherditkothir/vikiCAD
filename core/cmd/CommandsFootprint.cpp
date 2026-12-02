#include "CommandProcessor.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "io/NativeStore.h"
#include "io/altium/PcbLibWriter.h"
#include "io/kicad/KicadModBlock.h"
#include "io/kicad/KicadModIo.h"
#include "io/kicad/KicadModWriter.h"
#include "pcb/FootprintLib.h"
#include "pcb/LayerTable.h"

// LIB-1 — FOOTPRINT (pour a library footprint onto a board) and FOOTLIB (list /
// inspect the footprint library). The exact mirror of SYMBOL / SYMBLIB
// (cmd/CommandsSymbol.cpp), which is the point: the board half of the library
// answers to the same grammar as the schematic half.
//
//   FOOTPRINT R_0603 100,50           name, insertion point
//   FOOTPRINT R_0603 100,50 90        ... rotation in degrees
//   FOOTPRINT R_0603 100,50 90 X R7   ... mirror (X|Y|BOTH|NONE), designator
//
// Every stage after the point is optional; a bare `FOOTPRINT R_0603 100,50`
// takes rotation 0, no mirror and the library's own prefix for the designator.
//
//   FOOTLIB                  list the library (roots, footprints, trio links)
//   FOOTLIB R_0603           one footprint: its pads, in its own frame
//   FOOTLIB JSON [R_0603]    the same as JSON (machine twin of the two above)
//
//   EXPORTPCBLIB <out.PcbLib> [name ...]   the native footprints as ONE Altium
//                                          library (all of them when no name
//                                          is given)
//   EXPORTPCBLIB <folder> [name ...]       one `<NAME>.PcbLib` per footprint
//
//   IMPORTKICADMOD <f.kicad_mod> [out.vkd]  read the KiCad gateway IN: the
//                                          footprint, its pads/lines/arcs/polygons
//                                          and its 3D reference; with a second
//                                          argument, write it as a native library
//                                          document and re-read it
//   EXPORTKICADMOD <out.kicad_mod|dossier> [name ...]
//                                          the KiCad gateway OUT (card LIB-4)
//
// The second half of the Altium gateway (card LIB-3): the reader
// (io/altium/PcbLibIo.h) brings a library in, this writes one OUT of the native
// blocks, through io/altium/PcbLibWriter.h. Nothing is silently degraded: a
// footprint this writer cannot state refuses the whole export by name, and the
// file is re-read after writing (a fixed-point check) before the command says
// it succeeded.
//
// Both commands live in the single CommandProcessor, so the CLI `--exec`, the
// IPC `connect exec` and the GUI command line run the same code.

namespace viki {
namespace {

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

class FootprintCommand : public Command {
public:
    const char* name() const override { return "FOOTPRINT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("Footprint name (FOOTLIB lists them):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0:
            if (v.kind != InputValue::Kind::Keyword || v.text.isEmpty())
                return Step::cancelled();
            m_placement.name = v.text.trimmed(); // case-insensitive lookup, spelling kept
            m_stage = 1;
            return Step::cont(InputKind::Point, QStringLiteral("Insertion point:"));
        case 1:
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            m_placement.position = v.point;
            ctx.setLastPoint(v.point);
            m_stage = 2;
            return Step::cont(InputKind::Number, QStringLiteral("Rotation (degrees) <0>:"));
        case 2:
            if (v.kind == InputValue::Kind::Number)
                m_placement.rotationDeg = v.number;
            else if (v.kind != InputValue::Kind::Finish)
                return Step::cancelled();
            m_stage = 3;
            return Step::cont(InputKind::Keyword,
                              QStringLiteral("Mirror (X|Y|BOTH) <NONE>:"));
        case 3:
            if (v.kind == InputValue::Kind::Keyword) {
                const QString m = v.text.toUpper();
                if (m == QLatin1String("NONE"))
                    m_placement.mirror.clear();
                else if (m == QLatin1String("X") || m == QLatin1String("Y")
                         || m == QLatin1String("BOTH") || m == QLatin1String("XY"))
                    m_placement.mirror = m;
                else {
                    ctx.info(QStringLiteral("FOOTPRINT: mirror must be X, Y, BOTH or NONE "
                                            "(got '%1')").arg(v.text));
                    return Step::cancelled();
                }
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            m_stage = 4;
            // Designator as ONE text stage (like SYMBOL): a bare
            // `FOOTPRINT R_0603 20,20` therefore still terminates inside the
            // processor's implicit Finishes.
            return Step::cont(InputKind::Text,
                              QStringLiteral("Designator <NONE = auto> (blank = the library's "
                                             "prefix):"));
        case 4: {
            if (v.kind == InputValue::Kind::Text) {
                const QStringList parts = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                if (!parts.isEmpty()
                    && parts.front().compare(QLatin1String("NONE"), Qt::CaseInsensitive) != 0)
                    m_placement.designator = parts.front();
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            return build(ctx);
        }
        default:
            return Step::cancelled();
        }
    }

private:
    Step build(CommandContext& ctx)
    {
        const pcb::FootprintInsertResult r = pcb::insertFootprint(ctx.doc(), m_placement);
        if (!r.ok) {
            ctx.info(QStringLiteral("FOOTPRINT: %1").arg(r.error));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("FOOTPRINT %1 at %2 rot=%3 mirror=%4 designator=%5 pads=%6 "
                                "entities=%7")
                     .arg(r.blockName, coord(m_placement.position))
                     .arg(m_placement.rotationDeg, 0, 'f', 1)
                     .arg(m_placement.mirror.isEmpty() ? QStringLiteral("none")
                                                       : m_placement.mirror,
                          r.designator)
                     .arg(r.pads.size())
                     .arg(r.entities));
        for (const pcb::FootprintPad& p : r.pads)
            ctx.info(QStringLiteral("  pad %1 at %2 size=%3x%4 shape=%5 layer=%6")
                         .arg(p.designator, coord(p.centre))
                         .arg(p.size.w, 0, 'f', 3)
                         .arg(p.size.h, 0, 'f', 3)
                         .arg(pcb::padShapeToken(p.shape), pcb::pcbLayerField(p.layer)));
        for (const QString& n : r.notes)
            ctx.info(QStringLiteral("  note: %1").arg(n));
        return Step::done();
    }

    int m_stage = 0;
    pcb::FootprintPlacement m_placement;
};

class FootLibCommand : public Command {
public:
    const char* name() const override { return "FOOTLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Footprint name, or JSON [name] (empty = list):"));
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

        bool json = false;
        QString name;
        for (const QString& a : args) {
            if (a.compare(QLatin1String("JSON"), Qt::CaseSensitive) == 0)
                json = true;
            else
                name = a;
        }

        const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
        if (json) {
            QJsonObject root;
            root.insert(QStringLiteral("units"), QStringLiteral("mm"));
            QJsonArray roots;
            for (const QString& r : lib.roots)
                roots.append(r);
            root.insert(QStringLiteral("roots"), roots);
            QJsonArray warnings;
            for (const QString& w : lib.warnings)
                warnings.append(w);
            root.insert(QStringLiteral("warnings"), warnings);

            const auto padsJson = [](const std::vector<pcb::FootprintPad>& pads) {
                QJsonArray arr;
                for (const pcb::FootprintPad& p : pads) {
                    QJsonObject o;
                    o.insert(QStringLiteral("designator"), p.designator);
                    o.insert(QStringLiteral("centre"), QJsonArray{p.centre.x, p.centre.y});
                    o.insert(QStringLiteral("size"), QJsonArray{p.size.w, p.size.h});
                    o.insert(QStringLiteral("shape"), pcb::padShapeToken(p.shape));
                    o.insert(QStringLiteral("layer"), p.layer);
                    o.insert(QStringLiteral("layerName"), pcb::pcbLayerField(p.layer));
                    o.insert(QStringLiteral("rotation"), p.rotationDeg);
                    arr.append(o);
                }
                return arr;
            };
            const auto metaJson = [](const pcb::FootprintEntry& e) {
                QJsonObject o;
                o.insert(QStringLiteral("name"), e.name);
                o.insert(QStringLiteral("file"), e.file);
                o.insert(QStringLiteral("description"), e.description);
                o.insert(QStringLiteral("prefix"), e.prefix);
                o.insert(QStringLiteral("height_mm"), e.heightMm);
                o.insert(QStringLiteral("courtyard"),
                         QJsonObject{{QStringLiteral("w"), e.courtyardW},
                                     {QStringLiteral("h"), e.courtyardH}});
                o.insert(QStringLiteral("reference_layer"), e.referenceLayer);
                // The trio link, stated on every entry: that is what this
                // library adds to the repository.
                o.insert(QStringLiteral("symbol"), e.symbol);
                o.insert(QStringLiteral("model3d"), e.model3d);
                QJsonArray tags;
                for (const QString& t : e.tags)
                    tags.append(t);
                o.insert(QStringLiteral("tags"), tags);
                return o;
            };

            if (!name.isEmpty()) {
                const pcb::FootprintEntry* e = pcb::findFootprint(lib, name);
                if (!e) {
                    ctx.info(QStringLiteral("FOOTLIB: no footprint '%1' (%2 footprints in the "
                                            "library)").arg(name).arg(lib.entries.size()));
                    return Step::cancelled();
                }
                const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
                if (!def.ok) {
                    ctx.info(QStringLiteral("FOOTLIB: %1").arg(def.error));
                    return Step::cancelled();
                }
                QJsonObject o = metaJson(*e);
                o.insert(QStringLiteral("base"), QJsonArray{def.basePoint.x, def.basePoint.y});
                o.insert(QStringLiteral("entities"), def.entities);
                o.insert(QStringLiteral("pads"), padsJson(def.pads));
                root.insert(QStringLiteral("footprint"), o);
            } else {
                QJsonArray arr;
                for (const pcb::FootprintEntry& e : lib.entries) {
                    const pcb::FootprintDefinition def = pcb::loadFootprint(e);
                    QJsonObject o = metaJson(e);
                    o.insert(QStringLiteral("entities"), def.entities);
                    o.insert(QStringLiteral("pads"), padsJson(def.pads));
                    arr.append(o);
                }
                root.insert(QStringLiteral("footprints"), arr);
                // The component table: symbol ↔ footprint ↔ 3D model, by name.
                QJsonArray trio;
                for (const pcb::FootprintEntry& e : lib.entries) {
                    if (e.symbol.isEmpty() && e.model3d.isEmpty())
                        continue;
                    trio.append(QJsonObject{
                        {QStringLiteral("component"), e.name},
                        {QStringLiteral("symbol"), e.symbol},
                        {QStringLiteral("footprint"), e.name},
                        {QStringLiteral("model3d"), e.model3d},
                    });
                }
                root.insert(QStringLiteral("trio"), trio);
            }
            ctx.info(QString::fromUtf8(QJsonDocument(root).toJson()));
            return Step::done();
        }

        if (!name.isEmpty()) {
            const pcb::FootprintEntry* e = pcb::findFootprint(lib, name);
            if (!e) {
                ctx.info(QStringLiteral("FOOTLIB: no footprint '%1' (%2 footprints in the "
                                        "library)").arg(name).arg(lib.entries.size()));
                return Step::cancelled();
            }
            const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
            if (!def.ok) {
                ctx.info(QStringLiteral("FOOTLIB: %1").arg(def.error));
                return Step::cancelled();
            }
            for (const QString& line : pcb::footprintInfoText(def).split(QLatin1Char('\n')))
                ctx.info(line);
            return Step::done();
        }

        for (const QString& line : pcb::footprintListText(lib).split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }
};


class ExportPcbLibCommand : public Command {
public:
    const char* name() const override { return "EXPORTPCBLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Destination (.PcbLib file or a folder), then optional "
                                         "footprint names (FOOTLIB lists them):"));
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
            ctx.info(QStringLiteral("EXPORTPCBLIB: no destination — EXPORTPCBLIB <out.PcbLib> "
                                    "[name ...] or EXPORTPCBLIB <folder> [name ...]"));
            return Step::cancelled();
        }
        const QString destination = parts.takeFirst();

        const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
        std::vector<const pcb::FootprintEntry*> chosen;
        if (parts.isEmpty()) {
            for (const pcb::FootprintEntry& e : lib.entries)
                chosen.push_back(&e);
        } else {
            for (const QString& want : parts) {
                const pcb::FootprintEntry* e = pcb::findFootprint(lib, want);
                if (!e) {
                    ctx.info(QStringLiteral("EXPORTPCBLIB: no footprint '%1' (library: %2)")
                                 .arg(want, lib.entries.empty() ? QStringLiteral("empty")
                                                                  : [&lib] {
                                         QStringList n;
                                         for (const pcb::FootprintEntry& x : lib.entries)
                                             n << x.name;
                                         return n.join(QLatin1Char(' '));
                                     }()));
                    return Step::cancelled();
                }
                chosen.push_back(e);
            }
        }
        if (chosen.empty()) {
            ctx.info(QStringLiteral("EXPORTPCBLIB: the footprint library is empty (%1) — nothing "
                                    "to write").arg(lib.roots.join(QLatin1Char(' '))));
            return Step::cancelled();
        }

        // The blocks first, the file second: an export either states every
        // footprint it was asked for, or writes nothing at all.
        std::vector<PcbLibFootprint> footprints;
        QStringList refusals;
        for (const pcb::FootprintEntry* entry : chosen) {
            const pcb::FootprintDefinition def = pcb::loadFootprint(*entry);
            if (!def.ok) {
                refusals << QStringLiteral("%1: %2").arg(entry->name, def.error);
                continue;
            }
            const BlockDef* block = def.document->blockByName(entry->name);
            if (!block) {
                refusals << QStringLiteral("%1: %2 holds no block of that name")
                                .arg(entry->name, entry->file);
                continue;
            }
            const PcbLibBlockExport exported = pcbLibFootprintFromBlock(*block);
            for (const QString& note : exported.notes)
                ctx.info(QStringLiteral("  %1: note: %2").arg(entry->name, note));
            if (!exported.ok) {
                refusals << exported.error;
                continue;
            }
            footprints.push_back(exported.footprint);
        }
        if (!refusals.isEmpty()) {
            for (const QString& why : refusals)
                ctx.info(QStringLiteral("EXPORTPCBLIB: REFUSED — %1").arg(why));
            ctx.info(QStringLiteral("EXPORTPCBLIB: nothing was written"));
            return Step::cancelled();
        }

        const auto say = [&ctx](const PcbLibWriteReport& r) {
            if (!r.ok) {
                ctx.info(QStringLiteral("EXPORTPCBLIB: REFUSED — %1").arg(r.error));
                for (const QString& note : r.named)
                    ctx.info(QStringLiteral("  note: %1").arg(note));
                return false;
            }
            ctx.info(QStringLiteral("EXPORTPCBLIB: %1 — %2 footprint(s), %3 pad(s), %4 track(s), "
                                    "%5 arc(s), %6 fill(s), %7 region(s), %8 text(s), %9 model(s) "
                                    "— %10 byte(s), sha256 %11")
                         .arg(r.path)
                         .arg(r.footprints)
                         .arg(r.pads)
                         .arg(r.tracks)
                         .arg(r.arcs)
                         .arg(r.fills)
                         .arg(r.regions)
                         .arg(r.texts)
                         .arg(r.models)
                         .arg(r.bytes)
                         .arg(r.sha256));
            ctx.info(QStringLiteral("  digest(s): %1").arg(r.digest));
            ctx.info(QStringLiteral("  verified: the file re-reads and writes again to the same "
                                    "bytes (fixed point of the writer)"));
            for (const QString& note : r.named)
                ctx.info(QStringLiteral("  note: %1").arg(note));
            return true;
        };

        bool allOk = true;
        if (destination.endsWith(QLatin1String(".PcbLib"), Qt::CaseInsensitive)) {
            allOk = say(writePcbLibFile(destination, footprints));
        } else {
            const std::vector<PcbLibWriteReport> reports =
                writePcbLibDirectory(destination, footprints);
            for (const PcbLibWriteReport& r : reports)
                allOk = say(r) && allOk;
        }
        return allOk ? Step::done() : Step::cancelled();
    }
};

class ImportKicadModCommand : public Command {
public:
    const char* name() const override { return "IMPORTKICADMOD"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("KiCad footprint file (.kicad_mod), then optionally a "
                                         "native .vkd to write:"));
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
            ctx.info(QStringLiteral("IMPORTKICADMOD: no file — IMPORTKICADMOD <f.kicad_mod> "
                                    "[<out.vkd>]"));
            return Step::cancelled();
        }
        const QString file = parts.takeFirst();
        const QString out = parts.isEmpty() ? QString() : parts.takeFirst();

        const KicadModFootprint fp = readKicadMod(file);
        if (!fp.ok) {
            ctx.info(QStringLiteral("IMPORTKICADMOD: REFUSED — %1").arg(fp.error));
            return Step::cancelled();
        }

        BlockDef block;
        const KicadModBlockResult bridged = buildKicadModBlock(fp, block);
        if (!bridged.ok) {
            ctx.info(QStringLiteral("IMPORTKICADMOD: REFUSED — %1").arg(bridged.error));
            return Step::cancelled();
        }

        ctx.info(QStringLiteral("IMPORTKICADMOD: %1 — '%2', syntax %3, layer %4, attr %5 — "
                                "%6 pad(s), %7 graphic(s), %8 text(s), %9 model(s), height %10 mm")
                     .arg(file, fp.name,
                          fp.version == 0 ? QStringLiteral("legacy (module ...)")
                                          : QString::number(fp.version),
                          fp.layerName.isEmpty() ? QStringLiteral("?") : fp.layerName,
                          fp.attr.isEmpty() ? QStringLiteral("none") : fp.attr)
                     .arg(fp.pads.size())
                     .arg(fp.graphics.size())
                     .arg(fp.texts.size())
                     .arg(fp.models.size())
                     .arg(fp.heightMm, 0, 'f', 3));
        for (const QString& line : fp.padDescription())
            ctx.info(QStringLiteral("  pad %1").arg(line));
        for (const KicadModModel& m : fp.models) {
            ctx.info(QStringLiteral("  model %1 offset=(%2,%3,%4) scale=(%5,%6,%7) "
                                    "rotate=(%8,%9,%10)")
                         .arg(m.path)
                         .arg(m.offsetX, 0, 'f', 3)
                         .arg(m.offsetY, 0, 'f', 3)
                         .arg(m.offsetZ, 0, 'f', 3)
                         .arg(m.scaleX, 0, 'f', 3)
                         .arg(m.scaleY, 0, 'f', 3)
                         .arg(m.scaleZ, 0, 'f', 3)
                         .arg(m.rotateX, 0, 'f', 1)
                         .arg(m.rotateY, 0, 'f', 1)
                         .arg(m.rotateZ, 0, 'f', 1));
        }
        for (const QString& w : fp.warnings)
            ctx.info(QStringLiteral("  warning: %1").arg(w));
        ctx.info(QStringLiteral("  block: %1 pad(s), %2 stroke(s), %3 text(s)")
                     .arg(bridged.pads)
                     .arg(bridged.strokes)
                     .arg(bridged.texts));
        for (const QString& n : bridged.notes)
            ctx.info(QStringLiteral("  note: %1").arg(n));
        ctx.info(QStringLiteral("  digest: %1").arg(kicadModFootprintDigest(fp)));

        if (out.isEmpty())
            return Step::done();

        // The second argument turns "read into a BlockDef" into a document: the
        // same shape `share/footprints/*.vkd` has (one block per file), so the
        // result is usable by FOOTLIB and by the pour.
        Document doc;
        BlockDef* def = doc.createBlock(block.name, block.basePoint);
        def->entities = std::move(block.entities);
        def->meta = block.meta;
        QString saveError;
        if (!QDir().mkpath(QFileInfo(out).absolutePath())) {
            ctx.info(QStringLiteral("IMPORTKICADMOD: cannot create the folder of %1").arg(out));
            return Step::cancelled();
        }
        if (!NativeStore::save(doc, out, saveError)) {
            ctx.info(QStringLiteral("IMPORTKICADMOD: cannot write %1: %2").arg(out, saveError));
            return Step::cancelled();
        }
        std::unique_ptr<Document> back = NativeStore::load(out, saveError);
        const BlockDef* reread = back ? back->blockByName(fp.name) : nullptr;
        if (!reread) {
            ctx.info(QStringLiteral("IMPORTKICADMOD: %1 does not read back with a block '%2' (%3)")
                         .arg(out, fp.name, saveError));
            return Step::cancelled();
        }
        // The pads of the block BEFORE and AFTER the .vkd write must agree: a
        // library file that carries a different part than the one just read is
        // worse than no file at all.
        // `block` was MOVED into the document, so the before-picture is taken
        // from the document's own block.
        const std::vector<pcb::FootprintPad> before = pcb::readBlockPads(*def);
        const std::vector<pcb::FootprintPad> after = pcb::readBlockPads(*reread);
        bool same = before.size() == after.size();
        QString firstDiff;
        for (size_t i = 0; same && i < before.size(); ++i) {
            const pcb::FootprintPad& a = before[i];
            const pcb::FootprintPad& b = after[i];
            if (a.designator != b.designator || (a.centre - b.centre).length() > 1e-9
                || std::abs(a.size.w - b.size.w) > 1e-9 || std::abs(a.size.h - b.size.h) > 1e-9
                || a.shape != b.shape || a.layer != b.layer) {
                same = false;
                firstDiff = QStringLiteral("pad '%1'").arg(a.designator);
            }
        }
        if (!same) {
            ctx.info(QStringLiteral("IMPORTKICADMOD: the .vkd does not carry the same pads "
                                    "(%1), %2 before / %3 after")
                         .arg(firstDiff.isEmpty() ? QStringLiteral("count differs") : firstDiff)
                         .arg(before.size())
                         .arg(after.size()));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("IMPORTKICADMOD: wrote %1 (%2 entities, %3 pad(s)); re-read: the "
                                "same %3 pad(s)")
                     .arg(out)
                     .arg(reread->entities.size())
                     .arg(after.size()));
        return Step::done();
    }
};

class ExportKicadModCommand : public Command {
public:
    const char* name() const override { return "EXPORTKICADMOD"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Destination (.kicad_mod file or a folder), then optional "
                                         "footprint names (FOOTLIB lists them):"));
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
            ctx.info(QStringLiteral("EXPORTKICADMOD: no destination — EXPORTKICADMOD "
                                    "<out.kicad_mod|dossier> [name ...]"));
            return Step::cancelled();
        }
        const QString destination = parts.takeFirst();
        const bool oneFile = destination.endsWith(QLatin1String(".kicad_mod"), Qt::CaseInsensitive);

        const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
        std::vector<const pcb::FootprintEntry*> chosen;
        if (parts.isEmpty()) {
            for (const pcb::FootprintEntry& e : lib.entries)
                chosen.push_back(&e);
        } else {
            for (const QString& want : parts) {
                const pcb::FootprintEntry* e = pcb::findFootprint(lib, want);
                if (!e) {
                    ctx.info(QStringLiteral("EXPORTKICADMOD: no footprint '%1' (library: %2)")
                                 .arg(want, lib.entries.empty() ? QStringLiteral("empty")
                                                                : [&lib] {
                                       QStringList n;
                                       for (const pcb::FootprintEntry& x : lib.entries)
                                           n << x.name;
                                       return n.join(QLatin1Char(' '));
                                   }()));
                    return Step::cancelled();
                }
                chosen.push_back(e);
            }
        }
        if (chosen.empty()) {
            ctx.info(QStringLiteral("EXPORTKICADMOD: the footprint library is empty (%1) — nothing "
                                    "to write").arg(lib.roots.join(QLatin1Char(' '))));
            return Step::cancelled();
        }
        if (oneFile && chosen.size() != 1) {
            ctx.info(QStringLiteral("EXPORTKICADMOD: one .kicad_mod holds ONE footprint, and %1 "
                                    "were asked for — name a single footprint or a folder")
                         .arg(chosen.size()));
            return Step::cancelled();
        }

        // The footprints first, the file second: an export either states every
        // footprint it was asked for, or writes nothing at all.
        std::vector<KicadModFootprint> footprints;
        QStringList refusals;
        for (const pcb::FootprintEntry* entry : chosen) {
            const pcb::FootprintDefinition def = pcb::loadFootprint(*entry);
            if (!def.ok) {
                refusals << QStringLiteral("%1: %2").arg(entry->name, def.error);
                continue;
            }
            const BlockDef* block = def.document->blockByName(entry->name);
            if (!block) {
                refusals << QStringLiteral("%1: %2 holds no block of that name")
                                .arg(entry->name, entry->file);
                continue;
            }
            const KicadModBlockExport exported = kicadModFootprintFromBlock(*block);
            for (const QString& note : exported.notes)
                ctx.info(QStringLiteral("  %1: note: %2").arg(entry->name, note));
            if (!exported.ok) {
                refusals << exported.error;
                continue;
            }
            footprints.push_back(exported.footprint);
        }
        if (!refusals.isEmpty()) {
            for (const QString& why : refusals)
                ctx.info(QStringLiteral("EXPORTKICADMOD: REFUSED — %1").arg(why));
            ctx.info(QStringLiteral("EXPORTKICADMOD: nothing was written"));
            return Step::cancelled();
        }

        const auto say = [&ctx](const KicadModWriteReport& r) {
            if (!r.ok) {
                ctx.info(QStringLiteral("EXPORTKICADMOD: REFUSED — %1").arg(r.error));
                for (const QString& note : r.named)
                    ctx.info(QStringLiteral("  note: %1").arg(note));
                return false;
            }
            ctx.info(QStringLiteral("EXPORTKICADMOD: %1 — %2 pad(s), %3 graphic(s), %4 text(s), "
                                    "%5 model(s) — %6 byte(s), sha256 %7")
                         .arg(r.path)
                         .arg(r.pads)
                         .arg(r.graphics)
                         .arg(r.texts)
                         .arg(r.models)
                         .arg(r.bytes)
                         .arg(r.sha256));
            ctx.info(QStringLiteral("  digest: %1").arg(r.digest));
            ctx.info(QStringLiteral("  verified: the file re-reads and writes again to the same "
                                    "bytes, with the same digest (fixed point of the writer)"));
            return true;
        };

        if (oneFile) {
            const KicadModWriteReport r = writeKicadModFile(destination, footprints.front());
            return say(r) ? Step::done() : Step::cancelled();
        }
        bool allOk = true;
        const std::vector<KicadModWriteReport> reports =
            writeKicadModDirectory(destination, footprints);
        for (const KicadModWriteReport& r : reports)
            allOk = say(r) && allOk;
        return allOk ? Step::done() : Step::cancelled();
    }
};

template <typename T>
std::unique_ptr<Command> makeFp()
{
    return std::make_unique<T>();
}

} // namespace

void registerFootprintCommands(CommandProcessor& p)
{
    p.registerCommand(&makeFp<FootprintCommand>);
    p.registerCommand(&makeFp<FootLibCommand>);
    p.registerCommand(&makeFp<ExportPcbLibCommand>);
    p.registerCommand(&makeFp<ImportKicadModCommand>);
    p.registerCommand(&makeFp<ExportKicadModCommand>);
}

} // namespace viki
