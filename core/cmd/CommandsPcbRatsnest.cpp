#include "CommandProcessor.h"

#include <QFileInfo>

#include "io/PcbDocIo.h"
#include "pcb/Inspect.h"
#include "pcb/Ratsnest.h"

// PCB-A1 — the headless face of the ratsnest.
//
//   PCBRATSNEST [NET <nom>] [FILE <board.PcbDoc>]
//
// The canvas paints the edges; this command prints the SAME edges — the ends, the
// length and the layer — so the picture and the report cannot be two opinions.
// The counters answer the question the card asks: how many nets are still
// incomplete, how many connections are missing, and a digest that must not move
// between two identical requests.
//
// Read-only: nothing here mutates the document.
namespace viki {
namespace {

class PcbratsnestCommand : public Command {
public:
    const char* name() const override { return "PCBRATSNEST"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBRATSNEST [NET <nom>] [FILE <board.PcbDoc>] "
                                         "[blank = the open board]:"));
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

        QString net;
        QString file;
        const QStringList args = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (int i = 0; i < args.size(); ++i) {
            const QString key = args.at(i).toUpper();
            if (key == QLatin1String("NET") && i + 1 < args.size()) {
                net = args.at(++i);
            } else if (key == QLatin1String("FILE") && i + 1 < args.size()) {
                file = args.at(++i);
            } else if (!key.isEmpty()) {
                ctx.info(QStringLiteral("PCBRATSNEST: '%1' is not an argument (expected "
                                        "NET <nom> or FILE <board.PcbDoc>)")
                             .arg(args.at(i)));
                return Step::cancelled();
            }
        }

        if (!file.isEmpty()) {
            const PcbDocImportResult imp = importPcbDoc(file);
            if (!imp.ok) {
                ctx.info(QStringLiteral("PCBRATSNEST: %1").arg(imp.error));
                return Step::cancelled();
            }
            const pcb::RatsnestReport rep = pcb::computeRatsnest(*imp.document, net);
            print(ctx, rep, QFileInfo(file).fileName(), net);
            return Step::done();
        }

        if (!pcb::isBoard(ctx.doc())) {
            ctx.info(QStringLiteral("PCBRATSNEST: the open document is not a board (no "
                                    "entity carries a pcb.* role). Open a .PcbDoc, or "
                                    "use PCBRATSNEST FILE <board.PcbDoc>"));
            return Step::cancelled();
        }
        const pcb::RatsnestReport rep = pcb::computeRatsnest(ctx.doc(), net);
        print(ctx, rep, QStringLiteral("the open board"), net);
        return Step::done();
    }

private:
    static void print(CommandContext& ctx, const pcb::RatsnestReport& rep,
                      const QString& source, const QString& net)
    {
        for (const QString& line : pcb::ratsnestToText(rep, source, net).split(QLatin1Char('\n')))
            ctx.info(line);
    }
};

} // namespace

void registerPcbRatsnestCommands(CommandProcessor& p)
{
    p.registerCommand([] { return std::unique_ptr<Command>(new PcbratsnestCommand()); });
}

} // namespace viki
