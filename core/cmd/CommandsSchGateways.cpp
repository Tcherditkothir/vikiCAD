#include "CommandProcessor.h"

#include <QFileInfo>
#include <QStringList>

#include "sch/Hierarchy.h"
#include "sch/Netlist.h"
#include "sch/NetlistExport.h"
#include "sch/SchPlot.h"

// S4 — THE SCHEMATIC GATEWAYS, as verbs of the one CommandProcessor:
//
//   EXPORTNET [protel|kicad] <path>   the netlist, in a format another tool
//                                    reads (default: the extension decides —
//                                    .NET is Protel, .kicad_net is KiCad)
//   SCHPLOT <path.svg|.pdf|.dxf>      the sheet at 1:1 mm, drawn from the same
//                                    primitives as the canvas
//
// Both are READ-ONLY on the document: an export never mutates what it exports,
// which is why neither opens a transaction and neither can be undone — there is
// nothing to undo.
namespace viki {
namespace {

// The whole project when the sheet has children, the sheet itself otherwise.
// A hierarchy that cannot be resolved is NOT a reason to write a netlist that
// silently misses every child: we say it, and we fall back to the root only.
sch::Netlist netlistForExport(CommandContext& ctx, bool* project)
{
    *project = false;
    if (!sch::sheetSymbols(ctx.doc()).empty()) {
        sch::ProjectSheets proj = sch::buildProjectNetlist(ctx.doc());
        if (proj.ok) {
            *project = true;
            for (const QString& w : proj.warnings)
                ctx.info(QStringLiteral("EXPORTNET: %1").arg(w));
            return proj.netlist;
        }
        ctx.info(QStringLiteral("EXPORTNET: the hierarchy was not resolved (%1) — "
                                "exporting the root sheet only")
                     .arg(proj.error));
    }
    return sch::buildNetlist(ctx.doc());
}

class ExportNetCommand : public Command {
public:
    const char* name() const override { return "EXPORTNET"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Netlist format and file ([protel|kicad] path):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        const QStringList tokens = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (tokens.isEmpty()) {
            ctx.info(QStringLiteral("EXPORTNET: no file named"));
            return Step::cancelled();
        }
        QString format;
        QString path = tokens.last();
        if (tokens.size() >= 2)
            format = tokens.first();
        if (path.isEmpty()) {
            ctx.info(QStringLiteral("EXPORTNET: no file named"));
            return Step::cancelled();
        }

        bool project = false;
        const sch::Netlist nl = netlistForExport(ctx, &project);
        const QString design = QFileInfo(ctx.doc().filePath()).completeBaseName();
        const sch::NetExportResult r = sch::writeNetlist(nl, path, format, design);
        if (!r.ok) {
            ctx.info(QStringLiteral("EXPORTNET: %1").arg(r.error));
            return Step::cancelled();
        }
        for (const QString& w : r.warnings)
            ctx.info(QStringLiteral("EXPORTNET: %1").arg(w));
        ctx.info(QStringLiteral("EXPORTNET: %1 %2 — %3 component(s), %4 net(s), %5 pin(s), "
                                "%6 byte(s)%7")
                     .arg(r.format, r.path)
                     .arg(r.components)
                     .arg(r.nets)
                     .arg(r.pins)
                     .arg(r.bytes)
                     .arg(project ? QStringLiteral(" (project)") : QString()));
        ctx.info(QStringLiteral("documents the netlist is built from: %1 sheet(s), "
                                "%2 net(s) in the source document")
                     .arg(nl.stats.sheets)
                     .arg(nl.stats.nets));
        return Step::done();
    }
};

class SchPlotCommand : public Command {
public:
    const char* name() const override { return "SCHPLOT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Plot file (.svg, .pdf or .dxf):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        const QStringList tokens = v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (tokens.isEmpty()) {
            ctx.info(QStringLiteral("SCHPLOT: no file named"));
            return Step::cancelled();
        }
        const QString path = tokens.last();
        const sch::SchPlotResult r = sch::plotSch(ctx.doc(), path);
        for (const QString& w : r.warnings)
            ctx.info(QStringLiteral("SCHPLOT: %1").arg(w));
        if (!r.ok) {
            ctx.info(QStringLiteral("SCHPLOT: %1").arg(r.error));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("SCHPLOT: %1 %2 — %3 x %4 mm, %5 entity/ies, "
                                "%6 stroke(s), %7 text(s), %8 byte(s)")
                     .arg(r.format, r.path)
                     .arg(r.widthMm, 0, 'f', 1)
                     .arg(r.heightMm, 0, 'f', 1)
                     .arg(r.entities)
                     .arg(r.strokes)
                     .arg(r.texts)
                     .arg(r.bytes));
        return Step::done();
    }
};

std::unique_ptr<Command> makeExportNetCmd()
{
    return std::make_unique<ExportNetCommand>();
}

std::unique_ptr<Command> makeSchPlotCmd()
{
    return std::make_unique<SchPlotCommand>();
}

} // namespace

void registerSchGatewayCommands(CommandProcessor& p)
{
    p.registerCommand(&makeExportNetCmd);
    p.registerCommand(&makeSchPlotCmd);
}

} // namespace viki
