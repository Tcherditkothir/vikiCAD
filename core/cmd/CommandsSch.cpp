#include "CommandProcessor.h"

#include <QFile>
#include <QJsonDocument>
#include <QStringList>

#include "sch/Netlist.h"

// NETLIST — electrical connectivity of a schematic document, recomputed on
// demand from the geometry and the `sch.*` tags the importer leaves in each
// entity's extra() bag (socle A: the document stays a plain 2D drawing).
//
//   NETLIST                 text report: counts, one line per net, orphan pins
//   NETLIST BOM             bill of materials only
//   NETLIST JSON [path]     machine twin; written to `path` when given,
//                           printed line by line otherwise
//
// Connectivity never mutates the document: no transaction, nothing to undo.

namespace viki {
namespace {

class NetlistCommand : public Command {
public:
    const char* name() const override { return "NETLIST"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Options (TEXT|JSON|BOM) [path] <TEXT>:"));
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
            const QString u = a.toUpper();
            if (u == QLatin1String("TEXT") || u == QLatin1String("JSON")
                || u == QLatin1String("BOM"))
                mode = u;
            else
                path = a;
        }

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
};

std::unique_ptr<Command> makeNetlist()
{
    return std::make_unique<NetlistCommand>();
}

} // namespace

void registerSchCommands(CommandProcessor& p)
{
    p.registerCommand(&makeNetlist);
}

} // namespace viki
