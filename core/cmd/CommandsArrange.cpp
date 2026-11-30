#include "CommandProcessor.h"

#include <QStringList>

#include "edit/Arrange.h"

// M2 (PCB-B3) — ALIGN and DISTRIBUTE on the selection.
//
//   ALIGN LEFT|RIGHT|TOP|BOTTOM|CENTER-H|CENTER-V [REFS <ref> …]
//   DISTRIBUTE H|V [CENTERS|EDGES] [GAP <mm>] [REFS <ref> …]
//
// THE SUBJECT is the selection of the document, resolved into components
// (`sch.comp` / `pcb.comp` / an insert's DESIGNATOR) so clicking one pin moves
// the whole part. When the canvas selection is empty the cross-selection of M3
// is used — that is the path `SELECTPCB … WHERE …` then `ALIGN LEFT` takes. An
// explicit `REFS` tail names components directly, which is what a headless
// caller (and the gesture harness) needs.
//
// WHAT THE COMMAND ADDS TO arrange/ IS THE NAMING: it refuses on a board (see
// arrange::boardRefusal), it says which subject it used, and it prints the
// plan's reference line and the measured outcome — never a claim.
namespace viki {
namespace {

template <typename T>
std::unique_ptr<Command> make()
{
    return std::make_unique<T>();
}

// The items a command should arrange: REFS when the caller named components, the
// document selection otherwise, the cross-selection as the last resort.
bool resolveItems(CommandContext& ctx, const char* who, const QStringList& refs,
                  arrange::ItemSet& set)
{
    if (!refs.isEmpty()) {
        set = arrange::itemsOfComponents(ctx.doc(), refs);
        if (!set.ok)
            ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(who), set.error));
        return set.ok;
    }
    if (!ctx.selection().isEmpty()) {
        set = arrange::itemsFromSelection(ctx.doc(), ctx.selection().ids());
        if (!set.ok)
            ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(who), set.error));
        return set.ok;
    }
    if (!ctx.crossSelection().empty()) {
        set = arrange::itemsOfComponents(ctx.doc(), ctx.crossSelection().refs());
        if (!set.ok)
            ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(who), set.error));
        else
            ctx.info(QStringLiteral("%1: subject = the cross-selection (%2)")
                         .arg(QLatin1String(who), ctx.crossSelection().refs().join(QLatin1Char(' '))));
        return set.ok;
    }
    ctx.info(QStringLiteral(
                 "%1: nothing to arrange — select the components (SELECT, a canvas selection, or "
                 "SELECTPCB/SELECTSCH) or name them with REFS <ref> …")
                 .arg(QLatin1String(who)));
    return false;
}

// The `REFS <ref> …` tail, consumed from the end of the argument list. Returns
// the tokens before it.
QStringList takeRefs(QStringList& words, QStringList& refs)
{
    const int at = words.indexOf(QStringLiteral("REFS"));
    if (at < 0)
        return {};
    refs = words.mid(at + 1);
    words = words.mid(0, at);
    return refs;
}

void printOutcome(CommandContext& ctx, const char* who, const arrange::Plan& plan,
                  const arrange::Outcome& out)
{
    if (!out.applied) {
        ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(who), out.refusal));
        for (const QString& c : out.changed)
            ctx.info(QStringLiteral("  %1").arg(c));
        return;
    }
    if (out.nothingToDo) {
        ctx.info(QStringLiteral("%1: %2").arg(QLatin1String(who), out.report.value(0)));
        return;
    }
    ctx.info(QStringLiteral("%1: %2 item(s) arranged, %3 wire(s) followed")
                 .arg(QLatin1String(who))
                 .arg(out.items)
                 .arg(out.wires));
    for (const QString& line : out.report)
        ctx.info(line);
}

class AlignCommand : public Command {
public:
    const char* name() const override { return "ALIGN"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("ALIGN LEFT|RIGHT|TOP|BOTTOM|CENTER-H|CENTER-V "
                                         "[REFS <ref> …]:"));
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

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QStringList refs;
        takeRefs(words, refs);
        if (words.isEmpty()) {
            ctx.info(QStringLiteral("ALIGN: give the edge — LEFT, RIGHT, TOP, BOTTOM, CENTER-H or "
                                    "CENTER-V"));
            return Step::cancelled();
        }
        arrange::AlignEdge edge = arrange::AlignEdge::Left;
        if (!arrange::alignEdgeFromName(words.first(), &edge)) {
            ctx.info(QStringLiteral("ALIGN: '%1' is not an edge (LEFT, RIGHT, TOP, BOTTOM, "
                                    "CENTER-H, CENTER-V)")
                         .arg(words.first()));
            return Step::cancelled();
        }
        if (words.size() > 1) {
            ctx.info(QStringLiteral("ALIGN: unexpected '%1' after '%2' — the only tail is "
                                    "REFS <ref> …")
                         .arg(words.at(1), words.first()));
            return Step::cancelled();
        }

        QString why;
        if (arrange::boardRefusal(ctx.doc(), &why)) {
            ctx.info(QStringLiteral("ALIGN: %1").arg(why));
            return Step::cancelled();
        }

        arrange::ItemSet set;
        if (!resolveItems(ctx, "ALIGN", refs, set))
            return Step::cancelled();
        for (const QString& n : set.notes)
            ctx.info(QStringLiteral("  %1").arg(n));

        const arrange::Plan plan = arrange::planAlign(ctx.doc(), set.items, edge);
        const arrange::Outcome out = arrange::applyPlan(ctx.doc(), plan, true);
        printOutcome(ctx, "ALIGN", plan, out);
        return out.applied ? Step::done() : Step::cancelled();
    }
};

class DistributeCommand : public Command {
public:
    const char* name() const override { return "DISTRIBUTE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("DISTRIBUTE H|V [CENTERS|EDGES] [GAP <mm>] "
                                         "[REFS <ref> …]:"));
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

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QStringList refs;
        takeRefs(words, refs);
        if (words.isEmpty()) {
            ctx.info(QStringLiteral("DISTRIBUTE: give the axis — H or V"));
            return Step::cancelled();
        }
        const QString axisWord = words.takeFirst().toUpper();
        if (axisWord != QLatin1String("H") && axisWord != QLatin1String("V")) {
            ctx.info(QStringLiteral("DISTRIBUTE: '%1' is not an axis (H or V)").arg(axisWord));
            return Step::cancelled();
        }
        arrange::DistributeBasis basis = arrange::DistributeBasis::Centers;
        double gap = -1.0;
        while (!words.isEmpty()) {
            const QString w = words.takeFirst().toUpper();
            if (w == QLatin1String("CENTERS") || w == QLatin1String("CENTRES")) {
                basis = arrange::DistributeBasis::Centers;
            } else if (w == QLatin1String("EDGES")) {
                basis = arrange::DistributeBasis::Edges;
            } else if (w == QLatin1String("GAP")) {
                if (words.isEmpty()) {
                    ctx.info(QStringLiteral("DISTRIBUTE: GAP needs a distance in mm"));
                    return Step::cancelled();
                }
                bool ok = false;
                const double value = words.first().toDouble(&ok);
                if (!ok || value < 0.0) {
                    ctx.info(QStringLiteral("DISTRIBUTE: GAP '%1' is not a distance")
                                 .arg(words.first()));
                    return Step::cancelled();
                }
                gap = value;
                words.removeFirst();
                if (basis != arrange::DistributeBasis::Edges)
                    ctx.info(QStringLiteral("DISTRIBUTE: GAP applies to EDGES — using EDGES"));
                basis = arrange::DistributeBasis::Edges;
            } else {
                ctx.info(QStringLiteral("DISTRIBUTE: '%1' is not an option (CENTERS, EDGES, "
                                        "GAP <mm>)")
                             .arg(w));
                return Step::cancelled();
            }
        }

        QString why;
        if (arrange::boardRefusal(ctx.doc(), &why)) {
            ctx.info(QStringLiteral("DISTRIBUTE: %1").arg(why));
            return Step::cancelled();
        }

        arrange::ItemSet set;
        if (!resolveItems(ctx, "DISTRIBUTE", refs, set))
            return Step::cancelled();
        for (const QString& n : set.notes)
            ctx.info(QStringLiteral("  %1").arg(n));

        const arrange::Plan plan =
            arrange::planDistribute(ctx.doc(), set.items,
                                    axisWord == QLatin1String("H")
                                        ? arrange::DistributeAxis::Horizontal
                                        : arrange::DistributeAxis::Vertical,
                                    basis, gap);
        const arrange::Outcome out = arrange::applyPlan(ctx.doc(), plan, true);
        printOutcome(ctx, "DISTRIBUTE", plan, out);
        return out.applied ? Step::done() : Step::cancelled();
    }
};

} // namespace

void registerArrangeCommands(CommandProcessor& p)
{
    p.registerCommand(&make<AlignCommand>);
    p.registerCommand(&make<DistributeCommand>);
}

} // namespace viki
