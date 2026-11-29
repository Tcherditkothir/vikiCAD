#include "CommandProcessor.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QStringList>

#include "io/FileOpen.h"
#include "io/PcbDocIo.h"
#include "pcb/Connectivity.h"
#include "sch/Netlist.h"

#include "doc/EntitiesEx.h"

// NETLIST — electrical connectivity, recomputed on demand.
//
// Schematic side (S2): from the geometry and the `sch.*` tags the importer
// leaves in each entity's extra() bag (the document stays a plain 2D drawing).
//
//   NETLIST                 text report: counts, one line per net, orphan pins
//   NETLIST BOM             bill of materials only
//   NETLIST JSON [path]     machine twin; written to `path` when given,
//                           printed line by line otherwise
//
// Board side (S5): the .PcbDoc already names every net, so the board netlist is
// READ, not inferred — but it is rebuilt on demand from the `pcb.*` tags, so
// nothing can go stale after an edit.
//
//   NETLIST PCB [<file.PcbDoc>]   the board's nets (open board by default)
//   NETLIST CROSS <sch.vkd|.SchDoc>
//                                concordance report: the open BOARD against
//                                that schematic file, net by net
//
// Connectivity never mutates any document: no transaction, nothing to undo.

namespace viki {
namespace {

class NetlistCommand : public Command {
public:
    const char* name() const override { return "NETLIST"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Options (TEXT|JSON|BOM|PCB|CROSS) [path|sch file] "
                                         "<TEXT>:"));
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

        QString mode = QStringLiteral("TEXT");
        QString path;
        for (const QString& a : args) {
            QString u = a.toUpper();
            while (u.startsWith(QLatin1String("--")))
                u.remove(0, 2);
            if (u == QLatin1String("TEXT") || u == QLatin1String("JSON")
                || u == QLatin1String("BOM") || u == QLatin1String("PCB")
                || u == QLatin1String("CROSS"))
                mode = u;
            else
                path = a;
        }

        if (mode == QLatin1String("PCB"))
            return boardReport(ctx, path);
        if (mode == QLatin1String("CROSS"))
            return crossReport(ctx, path);

        const sch::Netlist nl = sch::buildNetlist(ctx.doc());

        if (mode == QLatin1String("JSON")) {
            const QByteArray bytes = QJsonDocument(sch::netlistToJson(nl)).toJson();
            if (path.isEmpty()) {
                ctx.info(QString::fromUtf8(bytes));
            } else {
                QFile f(path);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    ctx.info(QStringLiteral("cannot write %1: %2").arg(path, f.errorString()));
                    return Step::cancelled();
                }
                f.write(bytes);
                f.close();
                ctx.info(QStringLiteral("netlist json written: %1 (%2 bytes)")
                             .arg(path)
                             .arg(bytes.size()));
            }
            return Step::done();
        }

        const QString text = mode == QLatin1String("BOM") ? sch::bomToText(nl)
                                                          : sch::netlistToText(nl);
        const QStringList lines = text.split(QLatin1Char('\n'));
        for (const QString& line : lines)
            ctx.info(line);
        return Step::done();
    }

private:
    // NETLIST PCB [<file.PcbDoc>] — the board's nets, read from the file's own
    // net assignment (see io/PcbDocIo.h). No document is opened, no board is
    // drawn: this is the connectivity, not the artwork.
    static Step boardReport(CommandContext& ctx, const QString& path)
    {
        pcb::Connectivity c;
        QString label;
        if (!path.isEmpty()) {
            const PcbDocImportResult imp = importPcbDoc(path);
            if (!imp.ok) {
                ctx.info(QStringLiteral("NETLIST PCB: %1").arg(imp.error));
                return Step::cancelled();
            }
            c = pcb::buildConnectivity(*imp.document);
            label = QFileInfo(path).fileName();
        } else {
            c = pcb::buildConnectivity(ctx.doc());
            label = QStringLiteral("open document");
            if (c.entities == 0) {
                ctx.info(QStringLiteral("NETLIST PCB: no board is open (no pcb.* tags) — "
                                        "open a .PcbDoc or give a path"));
                return Step::cancelled();
            }
        }
        for (const QString& line : pcb::connectivityToText(c, label).split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }

    // NETLIST CROSS <sch.vkd|.SchDoc> — the OPEN BOARD against a schematic file.
    // The schematic side is loaded through the same openFileAny() dispatch the
    // GUI and the CLI `open` verb use, so a .vkd and a .SchDoc read identically.
    static Step crossReport(CommandContext& ctx, const QString& schPath)
    {
        if (schPath.isEmpty()) {
            ctx.info(QStringLiteral("NETLIST CROSS: name a schematic file (.vkd or .SchDoc)"));
            return Step::cancelled();
        }
        const pcb::Connectivity board = pcb::buildConnectivity(ctx.doc());
        if (board.entities == 0) {
            ctx.info(QStringLiteral("NETLIST CROSS: the open document carries no pcb.* tags — "
                                    "open the .PcbDoc first, then cross-check it against "
                                    "the schematic"));
            return Step::cancelled();
        }
        OpenFileResult opened = openFileAny(schPath);
        if (!opened.ok || !opened.document) {
            ctx.info(QStringLiteral("NETLIST CROSS: %1").arg(opened.error));
            return Step::cancelled();
        }
        const sch::Netlist nl = sch::buildNetlist(*opened.document);
        const pcb::CrossReport rep = pcb::crossCheck(nl, board);
        const QString text = pcb::crossToText(rep, QFileInfo(schPath).fileName(),
                                              QStringLiteral("open board"));
        for (const QString& line : text.split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }
};

std::unique_ptr<Command> makeNetlist()
{
    return std::make_unique<NetlistCommand>();
}

// WIRE x,y x,y [x,y ...] — a conductor, as DATA (S3.1).
//
// One polyline tagged `sch.role="wire"`: the netlist reads it like any imported
// wire. This is the data-level primitive the symbol proof needs; the INTERACTIVE
// wiring layer (click-to-click, pin/fil snapping before the grid, automatic
// junction dots) is card F2 and is not pre-empted here — no snap is applied, the
// coordinates are taken as given.
class WireCommand : public Command {
public:
    const char* name() const override { return "WIRE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text, QStringLiteral("Wire points (x,y x,y ...):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        std::vector<PolyVertex> verts;
        Vec2d last = ctx.lastPoint();
        if (v.kind == InputValue::Kind::Text) {
            const QStringList tokens = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            for (const QString& token : tokens) {
                const auto p = parsePointToken(token, last, ctx.unitFactor());
                if (!p) {
                    ctx.info(QStringLiteral("WIRE: cannot read point '%1'").arg(token));
                    return Step::cancelled();
                }
                verts.push_back(PolyVertex{*p, 0.0});
                last = *p;
            }
        }
        if (verts.size() < 2) {
            ctx.info(QStringLiteral("WIRE: give at least two points (x,y x,y ...)"));
            return Step::cancelled();
        }

        double length = 0.0;
        for (size_t i = 1; i < verts.size(); ++i)
            length += verts[i - 1].pos.distanceTo(verts[i].pos);
        const size_t count = verts.size();
        auto wire = std::make_unique<PolylineEntity>(std::move(verts), false);
        wire->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("wire"));
        ctx.doc().beginTransaction(QStringLiteral("WIRE"));
        ctx.doc().addEntity(std::move(wire));
        ctx.doc().commitTransaction();
        ctx.setLastPoint(last);
        ctx.info(QStringLiteral("wire: %1 vertices, %2 mm")
                     .arg(count)
                     .arg(length, 0, 'f', 3));
        return Step::done();
    }
};

std::unique_ptr<Command> makeWire()
{
    return std::make_unique<WireCommand>();
}

} // namespace

void registerSchCommands(CommandProcessor& p)
{
    p.registerCommand(&makeNetlist);
    p.registerCommand(&makeWire);
    // S3.1 — symbols and their library (CommandsSymbol.cpp).
    registerSymbolCommands(p);
}

} // namespace viki
