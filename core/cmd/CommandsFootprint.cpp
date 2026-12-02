#include "CommandProcessor.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "io/NativeStore.h"
#include "io/altium/PcbLibBlock.h"
#include "io/altium/PcbLibIo.h"
#include "io/altium/PcbLibWriter.h"
#include "io/kicad/KicadModBlock.h"
#include "io/kicad/KicadModIo.h"
#include "io/kicad/KicadModWriter.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/Footcheck.h"
#include "pcb/Footprint3d.h"
#include "pcb/FootprintLib.h"
#include "pcb/LayerTable.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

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
//   IMPORTPCBLIB <f.PcbLib|f.IntLib> [dossier|<out.vkd>]
//                                          the Altium library IN (card LIB-5):
//                                          one native .vkd per footprint, and
//                                          the embedded 3D body inflated into
//                                          `<dossier>/3d/` so the reference
//                                          resolves
//
//   FOOTPRINT3D <empreinte> [MEASURE] [JSON] [TOL <mm>]
//                                          the 3D body of a footprint: load the
//                                          STEP it references, place it with the
//                                          footprint's scale/offset/rotation,
//                                          confront its height to the declared
//                                          one, and put a body on every board
//                                          component whose PATTERN names it
//
//   FOOTCHECK [<empreinte>] [CLEARANCE <mm>] [MARGIN <mm>] [TOL <mm>]
//                                          VALIDATE before use (card LIB-6):
//                                          clearance between pads, drill inside
//                                          its copper, courtyard present and
//                                          containing every pad, pad 1 present
//                                          once, declared height against the 3D
//                                          body. No name = the whole library.
//                                          The clearance is READ, never
//                                          softened: `CLEARANCE` states it,
//                                          else the open board's Clearance rule
//                                          answers through the same chain
//                                          PCBDRC uses, else the Altium default
//                                          10 mil is quoted as such.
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

// A footprint's name as a FILE name: a library document is `<stem>.vkd`, and a
// name with a slash or a space in it would either leave the folder or make an
// ambiguous file. Everything outside [A-Za-z0-9._-] becomes '_' — the same rule
// the symbol gateway applies (io::symbolFileStem), stated here for the board
// half so the two do not have to share a header for four lines.
QString fileStem(const QString& name)
{
    QString out;
    out.reserve(name.size());
    for (const QChar c : name) {
        if (c.isLetterOrNumber() || c == QLatin1Char('.') || c == QLatin1Char('_')
            || c == QLatin1Char('-'))
            out.append(c);
        else
            out.append(QLatin1Char('_'));
    }
    if (out.isEmpty())
        out = QStringLiteral("footprint");
    return out;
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
                // LIB-10: `layer` names WHERE the rectangle was read — the
                // Altium format has no courtyard field, so it is a vendor's
                // convention (MECH15 for Altium's own libraries, MECH16 for
                // UltraLibrarian), and `rejected_layer` names the layer a
                // fallback did not use. Empty strings mean "not stated".
                o.insert(QStringLiteral("courtyard"),
                         QJsonObject{{QStringLiteral("w"), e.courtyardW},
                                     {QStringLiteral("h"), e.courtyardH},
                                     {QStringLiteral("layer"), e.courtyardLayer},
                                     {QStringLiteral("rejected_layer"),
                                      e.courtyardRejectedLayer}});
                o.insert(QStringLiteral("reference_layer"), e.referenceLayer);
                // The trio link, stated on every entry: that is what this
                // library adds to the repository.
                o.insert(QStringLiteral("symbol"), e.symbol);
                o.insert(QStringLiteral("model3d"), e.model3d);
                // THE 3D MODEL'S FILE REFERENCE (card LIB-5). `model` is null
                // when the footprint states none — which is the common case and
                // must be readable as such, not as an empty object — and
                // `model_present` says whether the file it names is on disk.
                QString resolved;
                const bool resolves = pcb::resolveFootprintModel(e, resolved, nullptr);
                o.insert(QStringLiteral("model"),
                         e.model.stated() ? pcb::footprintModelMeta(e.model)
                                          : QJsonValue(QJsonValue::Null));
                o.insert(QStringLiteral("model_resolved"), resolves ? resolved : QString());
                o.insert(QStringLiteral("model_present"),
                         resolves && QFileInfo::exists(resolved));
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

// ---------------------------------------------------------------------------
// IMPORTPCBLIB — THE ALTIUM FOOTPRINT LIBRARY IN, and the 3D body with it.
//
// The pair LIB-3 opened (native → .PcbLib) had no way back for a footprint
// LIBRARY: the only Altium entry was the ECO's one-off pour. This is the twin of
// IMPORTSCHLIB for the board half — one native `.vkd` per footprint, written into
// a folder and RE-READ before the command says it worked.
//
// AND THE 3D BODY TRAVELS (card LIB-5). Altium states a model as a NAME plus a
// placement and, when the body came with the library, a zlib STEP stream beside
// the model table. A native block can hold a REFERENCE, not a vendor binary, so
// the body is written where the reference can point — `<folder>/3d/<footprint>_
// <model>` — inflated from the stream, or copied from beside the source library
// when the record states an external model. A model this import cannot put on
// disk is NAMED; a path that resolves to nothing is never written in silence.
class ImportPcbLibCommand : public Command {
public:
    const char* name() const override { return "IMPORTPCBLIB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Altium footprint library (.PcbLib or .IntLib), then "
                                         "optionally the folder to write native .vkd documents "
                                         "into:"));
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
            ctx.info(QStringLiteral("IMPORTPCBLIB: no file — IMPORTPCBLIB <f.PcbLib|f.IntLib> "
                                    "[dossier|<out.vkd>]"));
            return Step::cancelled();
        }
        const QString file = parts.takeFirst();
        const QString out = parts.isEmpty() ? QString() : parts.takeFirst();
        // A folder is what a library is; a .vkd name means "the first footprint
        // only", the same convenience IMPORTSCHLIB offers for a symbol.
        const bool singleFile = out.endsWith(QLatin1String(".vkd"), Qt::CaseInsensitive);

        const PcbLibLibrary lib = readPcbLib(file);
        if (!lib.ok) {
            ctx.info(QStringLiteral("IMPORTPCBLIB: REFUSED — %1").arg(lib.error));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("IMPORTPCBLIB: %1 — %2 footprint(s), %3 pad(s), %4 model(s), "
                                "%5 inflated stream(s)")
                     .arg(file)
                     .arg(lib.footprints.size())
                     .arg(lib.stats.pads)
                     .arg(lib.stats.models)
                     .arg(lib.stats.inflatedStreams));
        for (const QString& w : lib.warnings)
            ctx.info(QStringLiteral("  warning: %1").arg(w));

        if (out.isEmpty()) {
            // Report only: what the library STATES, model reference included —
            // the answer to "does this file carry a body?".
            for (const PcbLibFootprint& fp : lib.footprints) {
                ctx.info(QStringLiteral("  %1: %2 pad(s), %3 track(s), %4 model(s)")
                             .arg(fp.name)
                             .arg(fp.padCount())
                             .arg(fp.tracks.size())
                             .arg(fp.models.size()));
                for (const PcbLibModel& m : fp.models)
                    ctx.info(QStringLiteral("    model '%1' %2 — id %3, rot %4/%5/%6 deg, dz %7 mm, "
                                            "offset %8,%9 mm, %10 byte(s)%11")
                                 .arg(m.name)
                                 .arg(m.embedded ? QStringLiteral("EMBEDDED in the library")
                                                 : QStringLiteral("external reference"))
                                 .arg(m.id)
                                 .arg(m.rotX, 0, 'f', 2)
                                 .arg(m.rotY, 0, 'f', 2)
                                 .arg(m.rotZ, 0, 'f', 2)
                                 .arg(m.dz, 0, 'f', 3)
                                 .arg(m.offset2d.x, 0, 'f', 3)
                                 .arg(m.offset2d.y, 0, 'f', 3)
                                 .arg(m.streamBytes)
                                 .arg(m.streamCompressed ? QStringLiteral(" (zlib)")
                                                         : QString()));
            }
            ctx.info(QStringLiteral("IMPORTPCBLIB: no destination — nothing was written"));
            return Step::done();
        }

        const QString folder = singleFile ? QFileInfo(out).absolutePath() : out;
        if (!QDir().mkpath(folder)) {
            ctx.info(QStringLiteral("IMPORTPCBLIB: cannot create the folder %1").arg(folder));
            return Step::cancelled();
        }
        const QString modelsFolder = QDir(folder).filePath(QStringLiteral("3d"));

        int written = 0;
        for (const PcbLibFootprint& fp : lib.footprints) {
            if (singleFile && written > 0) {
                ctx.info(QStringLiteral("IMPORTPCBLIB: one .vkd holds one footprint — name a "
                                        "folder to write the %1 footprints of this library")
                             .arg(lib.footprints.size()));
                return Step::cancelled();
            }
            BlockDef block;
            const PcbLibBlockResult built = buildPcbLibBlock(fp, block);
            for (const QString& note : built.notes)
                ctx.info(QStringLiteral("  %1: note: %2").arg(fp.name, note));
            if (!built.ok) {
                ctx.info(QStringLiteral("IMPORTPCBLIB: REFUSED — %1").arg(built.error));
                return Step::cancelled();
            }

            // ------------------------------------------------ the 3D body
            QString modelRef;      // what the .vkd will state
            bool modelOnDisk = false;
            if (!fp.models.empty()) {
                const PcbLibModel& m = fp.models.front();
                const QString leaf = fileStem(fp.name + QLatin1Char('_')
                                             + QFileInfo(m.name).fileName());
                QByteArray bytes;
                QString bodyError;
                if (!m.body.isEmpty()) {
                    if (!inflatePcbLibModelBody(m, bytes, &bodyError)) {
                        ctx.info(QStringLiteral("IMPORTPCBLIB: REFUSED — %1").arg(bodyError));
                        return Step::cancelled();
                    }
                } else {
                    // Not embedded: the body, if it exists, sits BESIDE the
                    // source library (how UltraLibrarian ships a .STEP next to an
                    // .IntLib). Copying it makes the reference resolvable; not
                    // finding it is NAMED, not papered over.
                    const QString beside =
                        QFileInfo(file).absoluteDir().filePath(QFileInfo(m.name).fileName());
                    QFile source(beside);
                    if (QFileInfo::exists(beside) && source.open(QIODevice::ReadOnly))
                        bytes = source.readAll();
                }
                if (!bytes.isEmpty()) {
                    if (!QDir().mkpath(modelsFolder)) {
                        ctx.info(QStringLiteral("IMPORTPCBLIB: cannot create the folder %1")
                                     .arg(modelsFolder));
                        return Step::cancelled();
                    }
                    const QString target = QDir(modelsFolder).filePath(leaf);
                    QFile outFile(target);
                    if (!outFile.open(QIODevice::WriteOnly)) {
                        ctx.info(QStringLiteral("IMPORTPCBLIB: cannot write %1").arg(target));
                        return Step::cancelled();
                    }
                    outFile.write(bytes);
                    outFile.close();
                    modelRef = QStringLiteral("3d/%1").arg(leaf);
                    modelOnDisk = true;
                    ctx.info(QStringLiteral("  %1: 3D body '%2' -> %3 (%4 byte(s))")
                                 .arg(fp.name, m.name, modelRef)
                                 .arg(bytes.size()));
                } else {
                    modelRef = m.name;
                    ctx.info(QStringLiteral("  %1: 3D model '%2' is a reference by NAME and no "
                                            "body travelled with the library — the .vkd states "
                                            "it, and it resolves only once that file sits beside "
                                            "the document")
                                 .arg(fp.name, m.name));
                }
                QJsonObject bag = block.meta.value(QLatin1String(pcb::kBlockMetaKey)).toObject();
                pcb::FootprintModelRef ref;
                pcb::footprintModelFromMeta(bag, ref);
                ref.path = modelRef;
                ref.embedded = modelOnDisk;
                bag[QStringLiteral("model")] = pcb::footprintModelMeta(ref);
                block.meta[QString::fromLatin1(pcb::kBlockMetaKey)] = bag;
            }

            // ------------------------------------------------ the document
            const QString outPath = QDir(folder).filePath(fileStem(fp.name) + QStringLiteral(".vkd"));
            Document doc;
            BlockDef* def = doc.createBlock(block.name, block.basePoint);
            def->entities = std::move(block.entities);
            def->meta = block.meta;
            QString saveError;
            if (!NativeStore::save(doc, outPath, saveError)) {
                ctx.info(QStringLiteral("IMPORTPCBLIB: cannot write %1: %2").arg(outPath, saveError));
                return Step::cancelled();
            }
            // Re-read BEFORE saying it worked: the pads and the model reference
            // are what the pour and FOOTPRINT3D will read.
            std::unique_ptr<Document> back = NativeStore::load(outPath, saveError);
            const BlockDef* reread = back ? back->blockByName(fp.name) : nullptr;
            if (!reread) {
                ctx.info(QStringLiteral("IMPORTPCBLIB: %1 does not read back with a block '%2' (%3)")
                             .arg(outPath, fp.name, saveError));
                return Step::cancelled();
            }
            const std::vector<pcb::FootprintPad> padsBack = pcb::readBlockPads(*reread);
            if (int(padsBack.size()) != fp.padCount()) {
                ctx.info(QStringLiteral("IMPORTPCBLIB: %1 reads back %2 pad(s) where the library "
                                        "states %3")
                             .arg(outPath)
                             .arg(padsBack.size())
                             .arg(fp.padCount()));
                return Step::cancelled();
            }
            pcb::FootprintEntry check;
            QString metaError;
            const bool metaOk = pcb::footprintMeta(reread->meta, check, &metaError);
            if (!modelRef.isEmpty()
                && (!metaOk || check.model.path != modelRef || check.model.embedded != modelOnDisk)) {
                ctx.info(QStringLiteral("IMPORTPCBLIB: %1 does not carry the 3D reference back "
                                        "(stated '%2', read '%3'%4)")
                             .arg(outPath, modelRef, check.model.path)
                             .arg(metaOk ? QString() : QStringLiteral("; %1").arg(metaError)));
                return Step::cancelled();
            }
            ctx.info(QStringLiteral("  %1: %2 entity/ies, %3 pad(s) — re-read identical%4")
                         .arg(QFileInfo(outPath).fileName())
                         .arg(reread->entities.size())
                         .arg(padsBack.size())
                         .arg(modelRef.isEmpty()
                                  ? QString()
                                  : QStringLiteral(", 3D reference '%1'").arg(modelRef)));
            ++written;
        }
        ctx.info(QStringLiteral("IMPORTPCBLIB: %1 footprint(s) written to %2")
                     .arg(written)
                     .arg(folder));
        return Step::done();
    }
};

// ---------------------------------------------------------------------------
// FOOTPRINT3D — THE 3D BODY OF A FOOTPRINT, loaded, measured and placed.
//
//   FOOTPRINT3D <empreinte>              load, measure, place on this board
//   FOOTPRINT3D <empreinte> MEASURE      the same load and measure, document untouched
//   FOOTPRINT3D <empreinte> TOL <mm>     the height tolerance the verdict uses
//   FOOTPRINT3D <empreinte> JSON         the machine twin of the lines above
//
// The model is read where its reference says (a `.vkd`'s own folder), placed with
// the footprint's scale/offset/rotation, and — when the open document carries a
// Components6 row whose PATTERN names this footprint — one body solid per model
// solid at that component's origin and rotation. Placing TWICE replaces: the
// `pcb.body3d` solids of the same component go first, inside one transaction, so
// one UNDO takes the whole operation back.
class Footprint3dCommand : public Command {
public:
    const char* name() const override { return "FOOTPRINT3D"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Footprint name (FOOTLIB lists them), then MEASURE "
                                         "[JSON] [TOL <mm>]:"));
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

        QString name;
        bool measureOnly = false;
        bool json = false;
        double tolerance = pcb::kModelHeightToleranceMm;
        for (int i = 0; i < args.size(); ++i) {
            const QString& a = args[i];
            if (a.compare(QLatin1String("JSON"), Qt::CaseInsensitive) == 0) {
                json = true;
            } else if (a.compare(QLatin1String("MEASURE"), Qt::CaseInsensitive) == 0) {
                measureOnly = true;
            } else if (a.compare(QLatin1String("TOL"), Qt::CaseInsensitive) == 0 && i + 1 < args.size()) {
                bool ok = false;
                const double t = args[++i].toDouble(&ok);
                if (!ok || t < 0.0) {
                    ctx.info(QStringLiteral("FOOTPRINT3D: TOL takes a millimetre value (got '%1')")
                                 .arg(args[i]));
                    return Step::cancelled();
                }
                tolerance = t;
            } else if (name.isEmpty()) {
                name = a;
            } else {
                ctx.info(QStringLiteral("FOOTPRINT3D: unexpected '%1' — FOOTPRINT3D <empreinte> "
                                        "[MEASURE] [JSON] [TOL <mm>]").arg(a));
                return Step::cancelled();
            }
        }
        if (name.isEmpty()) {
            ctx.info(QStringLiteral("FOOTPRINT3D: no footprint name — FOOTPRINT3D <empreinte> "
                                    "[MEASURE] [JSON] [TOL <mm>]"));
            return Step::cancelled();
        }

        const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
        const pcb::FootprintEntry* entry = pcb::findFootprint(lib, name);
        if (!entry) {
            ctx.info(QStringLiteral("FOOTPRINT3D: no footprint '%1' (%2 footprints in the "
                                    "library)").arg(name).arg(lib.entries.size()));
            return Step::cancelled();
        }
        const pcb::FootprintDefinition def = pcb::loadFootprint(*entry);
        if (!def.ok) {
            ctx.info(QStringLiteral("FOOTPRINT3D: %1").arg(def.error));
            return Step::cancelled();
        }

        const pcb::FootprintModelReport r =
            pcb::loadFootprintModel(measureOnly ? nullptr : &ctx.doc(), *entry, tolerance);

        const auto boxJson = [](const pcb::FootprintModelBox& b) {
            QJsonObject o;
            o.insert(QStringLiteral("valid"), b.valid);
            o.insert(QStringLiteral("x"), QJsonArray{b.xMin, b.xMax});
            o.insert(QStringLiteral("y"), QJsonArray{b.yMin, b.yMax});
            o.insert(QStringLiteral("z"), QJsonArray{b.zMin, b.zMax});
            o.insert(QStringLiteral("w"), b.width());
            o.insert(QStringLiteral("d"), b.depth());
            o.insert(QStringLiteral("h"), b.height());
            return o;
        };

        if (!r.stated) {
            // NO MODEL IS AN ANSWER, not a failure (card LIB-5, deliverable 5).
            ctx.info(QStringLiteral("FOOTPRINT3D %1: no model — %2").arg(entry->name, r.error));
            if (json) {
                QJsonObject o;
                o.insert(QStringLiteral("command"), QStringLiteral("FOOTPRINT3D"));
                o.insert(QStringLiteral("footprint"), entry->name);
                o.insert(QStringLiteral("stated"), false);
                o.insert(QStringLiteral("ok"), false);
                o.insert(QStringLiteral("placed"), false);
                o.insert(QStringLiteral("error"), r.error);
                ctx.info(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
            }
            return Step::done();
        }
        if (!r.ok) {
            ctx.info(QStringLiteral("FOOTPRINT3D %1: REFUSED — %2").arg(entry->name, r.error));
            if (json) {
                QJsonObject o;
                o.insert(QStringLiteral("command"), QStringLiteral("FOOTPRINT3D"));
                o.insert(QStringLiteral("footprint"), entry->name);
                o.insert(QStringLiteral("stated"), true);
                o.insert(QStringLiteral("ok"), false);
                o.insert(QStringLiteral("path"), r.path);
                o.insert(QStringLiteral("resolved"), r.resolvedPath);
                o.insert(QStringLiteral("error"), r.error);
                ctx.info(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
            }
            return Step::cancelled();
        }

        // ------------------------------------------------------------ lines
        ctx.info(QStringLiteral("FOOTPRINT3D %1: model '%2' (%3) — %4 byte(s), %5 solid(s)")
                     .arg(entry->name)
                     .arg(r.path)
                     .arg(entry->model.source.isEmpty() ? QStringLiteral("source unstated")
                                                        : entry->model.source)
                     .arg(r.bytes)
                     .arg(r.solids));
        ctx.info(QStringLiteral("  resolved %1").arg(r.resolvedPath));
        ctx.info(QStringLiteral("  bbox (footprint frame) x[%1,%2] y[%3,%4] z[%5,%6] = %7 x %8 x %9 mm")
                     .arg(r.modelBox.xMin, 0, 'f', 3)
                     .arg(r.modelBox.xMax, 0, 'f', 3)
                     .arg(r.modelBox.yMin, 0, 'f', 3)
                     .arg(r.modelBox.yMax, 0, 'f', 3)
                     .arg(r.modelBox.zMin, 0, 'f', 3)
                     .arg(r.modelBox.zMax, 0, 'f', 3)
                     .arg(r.modelBox.width(), 0, 'f', 3)
                     .arg(r.modelBox.depth(), 0, 'f', 3)
                     .arg(r.modelBox.height(), 0, 'f', 3));
        if (r.statedHeightMm > 0.0)
            ctx.info(QStringLiteral("  height: declared %1 mm, model %2 mm, delta %3 mm "
                                    "(tolerance %4 mm) — %5")
                         .arg(r.statedHeightMm, 0, 'f', 3)
                         .arg(r.modelHeightMm, 0, 'f', 3)
                         .arg(r.heightDeltaMm, 0, 'f', 3)
                         .arg(r.toleranceMm, 0, 'f', 3)
                         .arg(r.heightAgrees ? QStringLiteral("within tolerance")
                                             : QStringLiteral("BEYOND tolerance (signalled)")));
        else
            ctx.info(QStringLiteral("  height: the footprint declares none — the model measures "
                                    "%1 mm and there is nothing to confront it to")
                         .arg(r.modelHeightMm, 0, 'f', 3));
        for (const pcb::FootprintBodyPlacement& p : r.placements)
            ctx.info(QStringLiteral("  placed %1 at (%2,%3) rot %4 deg layer %5 — %6 solid(s), "
                                    "world bbox %7 x %8 x %9 mm")
                         .arg(p.designator)
                         .arg(p.origin.x, 0, 'f', 3)
                         .arg(p.origin.y, 0, 'f', 3)
                         .arg(p.rotationDeg, 0, 'f', 2)
                         .arg(p.altiumLayer)
                         .arg(p.solids)
                         .arg(p.worldBox.width(), 0, 'f', 3)
                         .arg(p.worldBox.depth(), 0, 'f', 3)
                         .arg(p.worldBox.height(), 0, 'f', 3));
        if (r.placed)
            ctx.info(QStringLiteral("  %1 body solid(s) written for %2 component(s), %3 replaced — "
                                    "one UNDO takes the whole placement back")
                         .arg(r.entitiesAdded)
                         .arg(r.placements.size())
                         .arg(r.entitiesRemoved));
        else if (measureOnly)
            ctx.info(QStringLiteral("  MEASURE: the document was not touched"));
        for (const QString& w : r.warnings)
            ctx.info(QStringLiteral("  note: %1").arg(w));

        // ------------------------------------------------------------- json
        if (json) {
            QJsonObject o;
            o.insert(QStringLiteral("command"), QStringLiteral("FOOTPRINT3D"));
            o.insert(QStringLiteral("footprint"), entry->name);
            o.insert(QStringLiteral("units"), QStringLiteral("mm"));
            o.insert(QStringLiteral("stated"), true);
            o.insert(QStringLiteral("ok"), true);
            o.insert(QStringLiteral("path"), r.path);
            o.insert(QStringLiteral("resolved"), r.resolvedPath);
            o.insert(QStringLiteral("bytes"), double(r.bytes));
            o.insert(QStringLiteral("solids"), r.solids);
            o.insert(QStringLiteral("box"), boxJson(r.modelBox));
            o.insert(QStringLiteral("height"),
                     QJsonObject{{QStringLiteral("stated_mm"), r.statedHeightMm},
                                 {QStringLiteral("model_mm"), r.modelHeightMm},
                                 {QStringLiteral("delta_mm"), r.heightDeltaMm},
                                 {QStringLiteral("tolerance_mm"), r.toleranceMm},
                                 {QStringLiteral("agrees"), r.heightAgrees}});
            o.insert(QStringLiteral("placed"), r.placed);
            o.insert(QStringLiteral("entities_added"), r.entitiesAdded);
            o.insert(QStringLiteral("entities_removed"), r.entitiesRemoved);
            QJsonArray places;
            for (const pcb::FootprintBodyPlacement& p : r.placements) {
                places.append(QJsonObject{
                    {QStringLiteral("designator"), p.designator},
                    {QStringLiteral("origin"), QJsonArray{p.origin.x, p.origin.y}},
                    {QStringLiteral("rotation"), p.rotationDeg},
                    {QStringLiteral("layer"), p.altiumLayer},
                    {QStringLiteral("solids"), p.solids},
                    {QStringLiteral("box"), boxJson(p.worldBox)},
                });
            }
            o.insert(QStringLiteral("placements"), places);
            QJsonArray warnings;
            for (const QString& w : r.warnings)
                warnings.append(w);
            o.insert(QStringLiteral("warnings"), warnings);
            ctx.info(QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)));
        }
        return Step::done();
    }
};

// FOOTCHECK — VALIDATE A FOOTPRINT BEFORE IT ENTERS A BOARD (card LIB-6).
//
//   FOOTCHECK                     the whole library
//   FOOTCHECK R_0603              one footprint
//   FOOTCHECK R_0603 CLEARANCE 0.2   the clearance threshold, stated
//   FOOTCHECK MARGIN 0.05         the annular-ring margin the drill check uses
//   FOOTCHECK TOL 0.10            the height tolerance (FOOTPRINT3D's vocabulary)
//
// THE THRESHOLD IS READ, NOT SOFTENED. The clearance comes from, in order:
//   1. `CLEARANCE <mm>` on the line — an explicit decision, quoted as such;
//   2. the OPEN BOARD's design model, through pcb::requiredClearance — the very
//      chain PCBDRC resolves (Clearance rule → set priority → matrix) — asked
//      for the pair `pad`/`pad` on the footprint's reference layer. The rule
//      that answered is quoted in every line that uses its number;
//   3. otherwise the Altium default clearance, 10 mil (0.254 mm), quoted as a
//      DEFAULT so nobody mistakes it for a rule this document stated.
// A library session has no rules of its own, which is why (3) exists at all —
// and why the sentence travels with the number.
class FootcheckCommand : public Command {
public:
    const char* name() const override { return "FOOTCHECK"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("FOOTCHECK [<footprint>] [CLEARANCE <mm>] [MARGIN <mm>] "
                                         "[TOL <mm>] (blank = the whole library):"));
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

        QString name;
        bool haveClearance = false;
        double clearanceMm = 0.0;
        QString clearanceSource;
        double marginMm = 0.0;
        double toleranceMm = pcb::kModelHeightToleranceMm;

        for (int i = 0; i < args.size(); ++i) {
            const QString& a = args.at(i);
            const bool hasNext = i + 1 < args.size();
            const auto millimetres = [&](const QString& token, double& out) {
                bool ok = false;
                const double mm = token.toDouble(&ok);
                if (!ok || mm < 0.0)
                    return false;
                out = mm;
                return true;
            };
            if (a.compare(QLatin1String("CLEARANCE"), Qt::CaseInsensitive) == 0) {
                if (!hasNext || !millimetres(args.at(i + 1), clearanceMm)) {
                    ctx.info(QStringLiteral("FOOTCHECK: CLEARANCE takes a millimetre value (got '%1')")
                                 .arg(hasNext ? args.at(i + 1) : QString()));
                    return Step::cancelled();
                }
                ++i;
                haveClearance = true;
                clearanceSource = QStringLiteral("CLEARANCE %1 mm from the command line")
                                      .arg(clearanceMm, 0, 'f', 4);
            } else if (a.compare(QLatin1String("MARGIN"), Qt::CaseInsensitive) == 0) {
                if (!hasNext || !millimetres(args.at(i + 1), marginMm)) {
                    ctx.info(QStringLiteral("FOOTCHECK: MARGIN takes a millimetre value (got '%1')")
                                 .arg(hasNext ? args.at(i + 1) : QString()));
                    return Step::cancelled();
                }
                ++i;
            } else if (a.compare(QLatin1String("TOL"), Qt::CaseInsensitive) == 0) {
                if (!hasNext || !millimetres(args.at(i + 1), toleranceMm)) {
                    ctx.info(QStringLiteral("FOOTCHECK: TOL takes a millimetre value (got '%1')")
                                 .arg(hasNext ? args.at(i + 1) : QString()));
                    return Step::cancelled();
                }
                ++i;
            } else if (name.isEmpty()) {
                name = a;
            } else {
                ctx.info(QStringLiteral("FOOTCHECK: unexpected '%1' — FOOTCHECK [<footprint>] "
                                        "[CLEARANCE <mm>] [MARGIN <mm>] [TOL <mm>]")
                             .arg(a));
                return Step::cancelled();
            }
        }

        // (2) THE BOARD'S OWN RULES, through the chain PCBDRC uses. A library
        // has no rules of its own, so this answers only when the open document
        // is a board that states them.
        if (!haveClearance) {
            const QJsonObject design = ctx.doc().pcbDesign();
            if (!design.isEmpty()) {
                pcb::NetClassSet classes;
                pcb::RuleLibrary rules;
                pcb::ClearanceMatrix matrix;
                pcb::pcbDesignFromJson(design, classes, rules, matrix);
                const int layer = 1;
                const pcb::ClearanceRequirement req = pcb::requiredClearance(
                    classes, rules, matrix, QStringLiteral("FOOTCHECK.1"), QStringLiteral("pad"),
                    QStringLiteral("FOOTCHECK.2"), QStringLiteral("pad"), layer);
                if (req.answered) {
                    haveClearance = true;
                    clearanceMm = req.mm;
                    // The threshold is printed ONCE by the checker, with four
                    // decimals; the source states only WHERE it came from, so
                    // the same number is not quoted twice with two roundings.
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
        // (3) The written default, quoted as a default.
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

        const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
        std::vector<pcb::FootcheckReport> reports;

        const auto inspect = [&](const pcb::FootprintDefinition& def) {
            pcb::FootcheckModel model;
            model.toleranceMm = toleranceMm;
            if (def.ok) {
                // The model is loaded by the module that owns the STEP reader
                // (pcb/Footprint3d.h); the checker only receives the measurement.
                const pcb::FootprintModelReport m =
                    pcb::loadFootprintModel(nullptr, def.entry, toleranceMm);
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
        };

        if (!name.isEmpty()) {
            const pcb::FootprintEntry* e = pcb::findFootprint(lib, name);
            if (!e) {
                ctx.info(QStringLiteral("FOOTCHECK: no footprint '%1' (%2 footprints in the "
                                        "library)").arg(name).arg(lib.entries.size()));
                return Step::cancelled();
            }
            const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
            if (!def.ok) {
                ctx.info(QStringLiteral("FOOTCHECK: %1").arg(def.error));
                return Step::cancelled();
            }
            inspect(def);
        } else {
            if (lib.entries.empty()) {
                ctx.info(QStringLiteral("FOOTCHECK: the library holds no footprint (roots: %1)")
                             .arg(lib.roots.join(QStringLiteral(", "))));
                return Step::cancelled();
            }
            for (const pcb::FootprintEntry& e : lib.entries)
                inspect(pcb::loadFootprint(e));
        }

        for (const pcb::FootcheckReport& r : reports) {
            for (const QString& line : pcb::footcheckToText(r).split(QLatin1Char('\n')))
                ctx.info(line);
        }
        if (reports.size() > 1)
            ctx.info(pcb::footcheckAggregateText(reports));
        for (const QString& w : lib.warnings)
            ctx.info(QStringLiteral("FOOTCHECK: library warning — %1").arg(w));
        return Step::done();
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
    p.registerCommand(&makeFp<ImportPcbLibCommand>);
    p.registerCommand(&makeFp<Footprint3dCommand>);
    p.registerCommand(&makeFp<FootcheckCommand>);
}

} // namespace viki
