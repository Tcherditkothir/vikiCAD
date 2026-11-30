#include "CommandProcessor.h"

#include <QFileInfo>
#include <QStringList>

#include "io/PcbDocWriter.h"

// PCB-A2 — the way back out of the editor.
//
//   EXPORTPCBDOC <out.PcbDoc> [FROM <board.PcbDoc>]
//
// Rewrites the Altium board the open document came from (io/PcbDocWriter.h), so
// a board that was edited in vikiCAD becomes a .PcbDoc again: readable by
// Altium, by KiCad's importer, by gerbv. The source is the path the importer
// recorded on the document ("pcb_source", persisted in the .vkd); FROM names
// another file when the document has none — a board opened from a .vkd, for
// instance.
//
// The report is the contract, and every line of it is a fact the writer proved:
// how many streams went into the container and how many carry the source's
// bytes unchanged, which records were rewritten, and — always — what this
// export did NOT carry. An export that refuses says why and writes nothing.
//
// Read-only with respect to the document: no transaction, no undo entry, and
// the source file is opened read-only and never written over.
namespace viki {
namespace {

class ExportPcbDocCommand : public Command {
public:
    const char* name() const override { return "EXPORTPCBDOC"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("EXPORTPCBDOC <out.PcbDoc> [FROM <board.PcbDoc>]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QString out;
        QString from;
        // FROM splits the line: "EXPORTPCBDOC <out> FROM <source>". Everything
        // after it is the path, so a directory with spaces survives.
        const int fromAt = text.toUpper().indexOf(QStringLiteral(" FROM "));
        if (fromAt >= 0) {
            out = text.left(fromAt).trimmed();
            QString rest = text.mid(fromAt + 6).trimmed();
            if (rest.startsWith(QLatin1Char('"')))
                rest = rest.mid(1);
            if (rest.endsWith(QLatin1Char('"')))
                rest.chop(1);
            from = rest;
        } else {
            out = text;
        }
        if (out.startsWith(QLatin1Char('"')))
            out = out.mid(1);
        if (out.endsWith(QLatin1Char('"')))
            out.chop(1);
        if (out.isEmpty()) {
            ctx.info(QStringLiteral("EXPORTPCBDOC: no output path — "
                                    "EXPORTPCBDOC <out.PcbDoc> [FROM <board.PcbDoc>]"));
            return Step::cancelled();
        }

        const QString source = from.isEmpty() ? ctx.doc().pcbSource() : from;
        if (source.isEmpty()) {
            ctx.info(QStringLiteral("EXPORTPCBDOC: this document does not know which .PcbDoc it "
                                    "came from (it was loaded from a .vkd) — name it: "
                                    "EXPORTPCBDOC %1 FROM <board.PcbDoc>")
                         .arg(out));
            return Step::cancelled();
        }

        const PcbDocWriteResult r = exportPcbDoc(ctx.doc(), source, out);
        if (!r.ok) {
            ctx.info(QStringLiteral("EXPORTPCBDOC: REFUSED — %1").arg(r.error));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("EXPORTPCBDOC: wrote %1").arg(r.outPath));
        ctx.info(QStringLiteral("  source        %1").arg(r.sourcePath));
        ctx.info(QStringLiteral("  streams       %1 (%2 carry the source's bytes unchanged)")
                     .arg(r.streams)
                     .arg(r.streamsIdentical));
        ctx.info(QStringLiteral("  records       %1 rewritten from the document")
                     .arg(r.recordsUpdated));
        if (r.recordsCreated > 0 || r.recordsDeleted > 0)
            ctx.info(QStringLiteral("  created       %1 record(s) · deleted %2 record(s) "
                                    "(the storage Header follows)")
                         .arg(r.recordsCreated)
                         .arg(r.recordsDeleted));
        ctx.info(QStringLiteral("  bytes         %1 · sha256 %2").arg(r.bytes).arg(r.outDigest));
        if (!r.carried.isEmpty()) {
            ctx.info(QStringLiteral("  carried:"));
            for (const QString& line : r.carried)
                ctx.info(QStringLiteral("    %1").arg(line));
        }
        if (!r.named.isEmpty()) {
            ctx.info(QStringLiteral("  named gaps (carried unchanged, not written back):"));
            for (const QString& line : r.named)
                ctx.info(QStringLiteral("    %1").arg(line));
        }
        return Step::done();
    }
};

std::unique_ptr<Command> makeExportPcbdoc() { return std::make_unique<ExportPcbDocCommand>(); }

} // namespace

void registerPcbDocWriteCommands(CommandProcessor& p)
{
    p.registerCommand(&makeExportPcbdoc);
}

} // namespace viki
