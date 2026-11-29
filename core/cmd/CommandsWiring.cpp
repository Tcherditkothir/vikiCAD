#include "CommandProcessor.h"

#include <QStringList>

#include "sch/Wiring.h"

// S3.2 — the wiring commands. All six live in the ONE CommandProcessor, so the
// CLI `--exec`, the IPC `connect exec` and the GUI command line run the same
// code and produce the same document (the channel parity this repository
// treats as a contract).
//
//   WIRE x,y x,y [x,y ...]        conductor; electrical snaps + automatic T junctions
//   JUNCTION x,y                  a dot at the snapped point (idempotent)
//   NLABEL NAME x,y [height]      net label naming the node at its anchor
//   POWER NAME x,y [height]       power port (global name)
//   PORT NAME x,y [width]         hierarchical port
//   BUS NAME x,y x,y [x,y ...]    a bus, drawn thicker and named
//
// Every point is snapped by sch/snapPoint: junction > pin tip > wire vertex >
// wire interior > grid. The electrical target WINS over the grid, always, and
// the stored vertex is an EXACT coincidence with it — that is what makes the
// netlist right. A NAME may be given before or after the point (`NLABEL SIG
// 10,0` and `NLABEL 10,0 SIG` are the same gesture); the point is the only
// token carrying a comma.

namespace viki {
namespace {

QStringList splitTokens(const InputValue& v)
{
    if (v.kind == InputValue::Kind::Text)
        return v.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return {};
}

// NAME + POINT [+ one number], in any order; the point is the token that parses
// as `x,y`. Returns false only when there is no point at all.
struct NamePoint {
    QString name;
    Vec2d point;
    double number = 0.0;
    bool hasNumber = false;
    bool hasNamePoint = false;
};

bool parseNamePoint(CommandContext& ctx, const QStringList& tokens, NamePoint& out,
                    QString& error)
{
    QStringList names;
    Vec2d last = ctx.lastPoint();
    for (const QString& token : tokens) {
        const auto p = parsePointToken(token, last, ctx.unitFactor());
        if (p && !out.hasNamePoint) {
            out.point = *p;
            out.hasNamePoint = true;
            ctx.setLastPoint(*p);
            continue;
        }
        if (!p) {
            bool okNum = false;
            const double d = token.toDouble(&okNum);
            if (okNum && out.hasNamePoint && !out.hasNumber) {
                out.number = d;
                out.hasNumber = true;
                continue;
            }
        }
        names << token;
    }
    out.name = names.join(QLatin1Char(' '));
    if (!out.hasNamePoint) {
        error = QStringLiteral("no point (x,y) in the arguments");
        return false;
    }
    return true;
}

void report(CommandContext& ctx, const char* verb, const sch::WiringResult& r)
{
    if (!r.ok) {
        ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(verb), r.error));
        return;
    }
    for (const QString& note : r.notes)
        ctx.info(note);
}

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

        std::vector<Vec2d> pts;
        Vec2d last = ctx.lastPoint();
        for (const QString& token : splitTokens(v)) {
            const auto p = parsePointToken(token, last, ctx.unitFactor());
            if (!p) {
                ctx.info(QStringLiteral("WIRE: cannot read point '%1'").arg(token));
                return Step::cancelled();
            }
            pts.push_back(*p);
            last = *p;
        }
        const sch::WiringResult r = sch::addWire(ctx.doc(), pts);
        report(ctx, "WIRE", r);
        if (!r.ok)
            return Step::cancelled();
        ctx.setLastPoint(last);
        return Step::done();
    }
};

class JunctionCommand : public Command {
public:
    const char* name() const override { return "JUNCTION"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text, QStringLiteral("Junction point (x,y):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        NamePoint arg;
        QString error;
        if (!parseNamePoint(ctx, splitTokens(v), arg, error)) {
            ctx.info(QStringLiteral("JUNCTION: %1").arg(error));
            return Step::cancelled();
        }
        const sch::WiringResult r = sch::addJunction(ctx.doc(), arg.point);
        report(ctx, "JUNCTION", r);
        return r.ok ? Step::done() : Step::cancelled();
    }
};

// NLABEL and POWER share everything but the role and the glyph.
class AnchorCommand : public Command {
public:
    AnchorCommand(bool power) : m_power(power) {}
    const char* name() const override { return m_power ? "POWER" : "NLABEL"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          m_power ? QStringLiteral("Power net name and point (NAME x,y [height]):")
                                  : QStringLiteral("Net name and anchor (NAME x,y [height]):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        NamePoint arg;
        QString error;
        if (!parseNamePoint(ctx, splitTokens(v), arg, error)) {
            ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(name()), error));
            return Step::cancelled();
        }
        const double height = arg.hasNumber ? arg.number : 2.0;
        const sch::WiringResult r =
            m_power ? sch::addPowerPort(ctx.doc(), arg.name, arg.point, height)
                    : sch::addNetLabel(ctx.doc(), arg.name, arg.point, height);
        report(ctx, name(), r);
        return r.ok ? Step::done() : Step::cancelled();
    }

private:
    bool m_power;
};

class PortCommand : public Command {
public:
    const char* name() const override { return "PORT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Port name and point (NAME x,y [width]):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        NamePoint arg;
        QString error;
        if (!parseNamePoint(ctx, splitTokens(v), arg, error)) {
            ctx.info(QStringLiteral("PORT: %1").arg(error));
            return Step::cancelled();
        }
        const sch::WiringResult r =
            sch::addPort(ctx.doc(), arg.name, arg.point, arg.hasNumber ? arg.number : 0.0);
        report(ctx, "PORT", r);
        return r.ok ? Step::done() : Step::cancelled();
    }
};

class BusCommand : public Command {
public:
    const char* name() const override { return "BUS"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("Bus name and points (NAME x,y x,y ...):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QStringList names;
        std::vector<Vec2d> pts;
        Vec2d last = ctx.lastPoint();
        for (const QString& token : splitTokens(v)) {
            const auto p = parsePointToken(token, last, ctx.unitFactor());
            if (!p) {
                names << token; // the bus name (first non-point token wins)
                continue;
            }
            pts.push_back(*p);
            last = *p;
        }
        const sch::WiringResult r =
            sch::addBus(ctx.doc(), names.isEmpty() ? QString() : names.first(), pts);
        report(ctx, "BUS", r);
        if (!r.ok)
            return Step::cancelled();
        ctx.setLastPoint(last);
        return Step::done();
    }
};

} // namespace

// CommandFactory is a plain function pointer: one maker per verb (the anchor
// pair shares a class, so it gets two makers rather than a capturing lambda).
std::unique_ptr<Command> makeWireCmd()
{
    return std::make_unique<WireCommand>();
}
std::unique_ptr<Command> makeJunctionCmd()
{
    return std::make_unique<JunctionCommand>();
}
std::unique_ptr<Command> makeNetLabelCmd()
{
    return std::make_unique<AnchorCommand>(false);
}
std::unique_ptr<Command> makePowerCmd()
{
    return std::make_unique<AnchorCommand>(true);
}
std::unique_ptr<Command> makePortCmd()
{
    return std::make_unique<PortCommand>();
}
std::unique_ptr<Command> makeBusCmd()
{
    return std::make_unique<BusCommand>();
}

void registerWiringCommands(CommandProcessor& p)
{
    p.registerCommand(&makeWireCmd);
    p.registerCommand(&makeJunctionCmd);
    p.registerCommand(&makeNetLabelCmd);
    p.registerCommand(&makePowerCmd);
    p.registerCommand(&makePortCmd);
    p.registerCommand(&makeBusCmd);
}

} // namespace viki
