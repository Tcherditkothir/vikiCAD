#include "CommandProcessor.h"

#include <QFileInfo>

#include "io/PcbDocIo.h"
#include "pcb/Connectivity.h"

// PCBINFO — raw counters of an Altium PCB (.PcbDoc), "diagnostic for a human".
//
//   PCBINFO                 the board already open (reads its pcb.* tags)
//   PCBINFO <file.PcbDoc>   that file, read from disk (.PcbDoc is never written)
//
// Every number printed here has an independent twin: KiCad 9.0.8's
// ALTIUM_DESIGNER importer reads the same file and reports the same board, and
// the numbers in docs/DEVLOG.md (2026-11-29) are the line-by-line comparison.
// The counters are therefore chosen to be comparable one for one: named nets,
// footprints, pads, pads without net, tracks, vias, polygon pours, and the
// copper objects that carry a net.
//
// Read-only: no transaction is opened, nothing is mutated, and .PcbDoc is only
// ever opened for reading.

namespace viki {
namespace {

class PcbinfoCommand : public Command {
public:
    const char* name() const override { return "PCBINFO"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PcbDoc path [blank = the open board]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();

        QString path;
        if (v.kind == InputValue::Kind::Text)
            path = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (!path.isEmpty()) {
            const PcbDocImportResult imp = importPcbDoc(path);
            if (!imp.ok) {
                ctx.info(QStringLiteral("PCBINFO: %1").arg(imp.error));
                return Step::cancelled();
            }
            report(ctx, imp.stats, imp.warnings, QFileInfo(path).fileName());
            return Step::done();
        }

        // No path: the open document must be a board (its entities carry the
        // pcb.* tags). Say so by name rather than printing an empty report.
        const pcb::Connectivity c = pcb::buildConnectivity(ctx.doc());
        if (c.entities == 0) {
            ctx.info(QStringLiteral("PCBINFO: no board is open (no pcb.* tags in the "
                                    "document) — open a .PcbDoc or give a path"));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("PCB connectivity of the open document"));
        for (const QString& line : pcb::connectivityToText(c, QStringLiteral("open document"))
                                       .split(QLatin1Char('\n')))
            ctx.info(line);
        return Step::done();
    }

private:
    static void report(CommandContext& ctx, const PcbDocStats& st, const QStringList& warnings,
                       const QString& label)
    {
        ctx.info(QStringLiteral("PcbDoc %1").arg(label));
        ctx.info(QStringLiteral("  nets (named)          %1").arg(st.nets));
        ctx.info(QStringLiteral("  components            %1").arg(st.components));
        ctx.info(QStringLiteral("  pads                  %1  (without net: %2)")
                     .arg(st.pads)
                     .arg(st.padsWithoutNet));
        ctx.info(QStringLiteral("  tracks                %1  (with net: %2)")
                     .arg(st.tracks)
                     .arg(st.tracksWithNet));
        ctx.info(QStringLiteral("  arcs                  %1  (with net: %2)")
                     .arg(st.arcs)
                     .arg(st.arcsWithNet));
        ctx.info(QStringLiteral("  vias                  %1  (with net: %2)")
                     .arg(st.vias)
                     .arg(st.viasWithNet));
        ctx.info(QStringLiteral("  fills                 %1  (with net: %2)")
                     .arg(st.fills)
                     .arg(st.fillsWithNet));
        ctx.info(QStringLiteral("  regions               %1  (with net: %2)")
                     .arg(st.regions)
                     .arg(st.regionsWithNet));
        ctx.info(QStringLiteral("  polygon pours         %1").arg(st.polygons));
        ctx.info(QStringLiteral("  copper objects (netted) %1").arg(st.copperObjects));
        ctx.info(QStringLiteral("  net-less copper/artwork  %1 (mechanical + overlay: drawn, "
                                "not copper)")
                     .arg(st.drawings));
        ctx.info(QStringLiteral("  designators drawn     %1").arg(st.texts));
        ctx.info(QStringLiteral("  entities              %1  (skipped records: %2)")
                     .arg(st.entities)
                     .arg(st.skipped));
        ctx.info(QStringLiteral("  copper extents        x %1..%2 mm  y %3..%4 mm  (%5 x %6 mm)")
                     .arg(st.minX, 0, 'f', 3)
                     .arg(st.maxX, 0, 'f', 3)
                     .arg(st.minY, 0, 'f', 3)
                     .arg(st.maxY, 0, 'f', 3)
                     .arg(st.maxX - st.minX, 0, 'f', 3)
                     .arg(st.maxY - st.minY, 0, 'f', 3));
        ctx.info(QStringLiteral("  layers                %1").arg(st.layers.join(QLatin1Char(' '))));
        for (const QString& w : warnings)
            ctx.info(QStringLiteral("  warning: %1").arg(w));
    }
};

std::unique_ptr<Command> makePcbinfo()
{
    return std::make_unique<PcbinfoCommand>();
}

} // namespace

void registerPcbCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbinfo);
}

} // namespace viki
