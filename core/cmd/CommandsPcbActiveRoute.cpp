#include "CommandProcessor.h"

#include <QStringList>

#include <cmath>

#include "io/QueryJson.h"
#include "pcb/ActiveRoute.h"
#include "pcb/Drc.h"

// PCB-B6 (M8) — the headless face of ACTIVEROUTE: route a BUNDLE of connections
// along a hand-drawn guide, one lane per connection, each lane on its own
// rule-resolved width, spaced by the rules' own clearance.
//
//   ACTIVEROUTE NET <name> NET <name> … GUIDE <x,y> <x,y> … [LAYER <n>]
//               [MODE STOP|WALKAROUND|PUSHSHOVE|CROSS|IGNORE] [GAP <mm>] [NOGLOSS]
//               [CHANGE <net|*> <layer> AT <guide point>] …
//
// PCB-M8v — `CHANGE` is the lane's STACK: at guide point `<point>` (counted from
// 1, the points as typed) that lane's copper moves from `LAYER` to `<layer>` and
// ONE through via joins the two, sized by the board's own RoutingVias rule. No
// diameter is typed here: a hard-coded via would be a value the board never
// stated. `*` names every lane of the bundle; a net name restricts it, and a
// later clause overrides an earlier one for the lanes they share.
//
// A NET names a net, not a connection: a net whose copper sits in N islands
// misses N-1 connections and takes N-1 lanes (PCB-M8c). One NET is therefore a
// legitimate request — `ACTIVEROUTE NET NetD10_3` routes its two links — and the
// bundle's floor is two LANES, not two nets.
//
// The guide is the "river": a polyline the user traced, and the route follows
// it. One command, ONE transaction: a single UNDO brings the whole bundle back
// (the card's own criterion). When the corridor cannot hold the bundle cleanly,
// the transaction is ROLLED BACK — the refusal names the net, the hop, the
// obstacle and the two distances, and the board is left exactly as it was.
//
// The guardrail is published around the mutation, as PCBGLOSS does it: PCBDRC
// before → after, and the document digest before → after.
namespace viki {
namespace {

class ActiverouteCommand : public Command {
public:
    const char* name() const override { return "ACTIVEROUTE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("ACTIVEROUTE NET <name> NET <name> … GUIDE <x,y> <x,y> … "
                                         "[LAYER <n>] [CHANGE <net|*> <layer> AT <point>] "
                                         "[MODE STOP|WALKAROUND|PUSHSHOVE|IGNORE] "
                                         "[GAP <mm>] [NOGLOSS]:"));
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

        pcb::ActiveRouteOptions options;
        options.layer = 1;
        bool haveGuide = false;

        const QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (int i = 0; i < words.size(); ++i) {
            const QString key = words.at(i).toUpper();
            if (key == QLatin1String("NET")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE NET: name the net"));
                    return Step::cancelled();
                }
                options.nets.push_back(words.at(++i));
                continue;
            }
            if (key == QLatin1String("GUIDE")) {
                // The guide runs until the next keyword; a keyword is a bare word,
                // a point carries a comma.
                haveGuide = true;
                while (i + 1 < words.size()) {
                    const QString& w = words.at(i + 1);
                    if (!w.contains(QLatin1Char(',')))
                        break;
                    const QStringList xy = w.split(QLatin1Char(','));
                    bool okX = false, okY = false;
                    const double x = xy.value(0).toDouble(&okX);
                    const double y = xy.value(1).toDouble(&okY);
                    if (xy.size() != 2 || !okX || !okY) {
                        ctx.info(QStringLiteral("ACTIVEROUTE GUIDE: '%1' is not a point x,y (mm)")
                                     .arg(w));
                        return Step::cancelled();
                    }
                    options.guide.push_back(Vec2d{x, y});
                    ++i;
                }
                continue;
            }
            if (key == QLatin1String("LAYER")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE LAYER: give a copper layer number (1..32)"));
                    return Step::cancelled();
                }
                bool ok = false;
                const int layer = words.at(++i).toInt(&ok);
                if (!ok || layer < 1 || layer > 32) {
                    ctx.info(QStringLiteral("ACTIVEROUTE LAYER: '%1' is not a copper layer number "
                                            "(1..32)")
                                 .arg(words.at(i)));
                    return Step::cancelled();
                }
                options.layer = layer;
                continue;
            }
            if (key == QLatin1String("CHANGE")) {
                // PCB-M8v — CHANGE <net|*> <layer> AT <guide point>, the point
                // counted from 1 as typed (the report prints the same number).
                if (i + 4 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: give CHANGE <net|*> <layer> AT "
                                            "<guide point> — the point counted from 1"));
                    return Step::cancelled();
                }
                pcb::LaneStack st;
                const QString who = words.at(++i);
                st.net = who == QLatin1String("*") ? QString() : who;
                bool okLayer = false;
                st.to = words.at(++i).toInt(&okLayer);
                if (!okLayer || st.to < 1 || st.to > 32) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: '%1' is not a copper layer number "
                                            "(1..32)")
                                 .arg(words.at(i)));
                    return Step::cancelled();
                }
                if (words.at(++i).toUpper() != QLatin1String("AT")) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: expected AT before the guide point, "
                                            "got '%1'")
                                 .arg(words.at(i)));
                    return Step::cancelled();
                }
                bool okPoint = false;
                const int point = words.at(++i).toInt(&okPoint);
                if (!okPoint || point < 1) {
                    ctx.info(QStringLiteral("ACTIVEROUTE CHANGE: '%1' is not a guide point (counted "
                                            "from 1)")
                                 .arg(words.at(i)));
                    return Step::cancelled();
                }
                st.changeAt = point - 1;
                options.stacks.push_back(st);
                continue;
            }
            if (key == QLatin1String("MODE")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE MODE: STOP, WALKAROUND, PUSHSHOVE or "
                                            "IGNORE"));
                    return Step::cancelled();
                }
                if (!pcb::parseConflictMode(words.at(++i), options.mode)) {
                    ctx.info(QStringLiteral("ACTIVEROUTE MODE: '%1' is not STOP, WALKAROUND, "
                                            "PUSHSHOVE or IGNORE")
                                 .arg(words.at(i)));
                    return Step::cancelled();
                }
                continue;
            }
            if (key == QLatin1String("GAP")) {
                if (i + 1 >= words.size()) {
                    ctx.info(QStringLiteral("ACTIVEROUTE GAP: give a distance in mm"));
                    return Step::cancelled();
                }
                bool ok = false;
                const double mm = words.at(++i).toDouble(&ok);
                if (!ok || mm < 0.0) {
                    ctx.info(QStringLiteral("ACTIVEROUTE GAP: '%1' is not a distance >= 0 mm")
                                 .arg(words.at(i)));
                    return Step::cancelled();
                }
                options.extraGap = mm;
                continue;
            }
            if (key == QLatin1String("NOGLOSS")) {
                options.gloss = false;
                continue;
            }
            ctx.info(QStringLiteral("ACTIVEROUTE: '%1' is not an argument — NET <name>, GUIDE "
                                    "<x,y> …, LAYER <n>, CHANGE <net|*> <layer> AT <point>, "
                                    "MODE <mode>, GAP <mm>, NOGLOSS")
                         .arg(words.at(i)));
            return Step::cancelled();
        }

        if (options.nets.empty()) {
            ctx.info(QStringLiteral("ACTIVEROUTE: name at least one net (NET <a> NET <b> …) — a "
                                    "bundle is what this gesture routes"));
            return Step::cancelled();
        }
        if (!haveGuide || options.guide.size() < 2) {
            ctx.info(QStringLiteral("ACTIVEROUTE: GUIDE <x,y> <x,y> … needs at least two points — "
                                    "the river is what the lanes follow"));
            return Step::cancelled();
        }

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        const QJsonObject design = ctx.doc().pcbDesign();
        if (design.isEmpty()) {
            ctx.info(QStringLiteral("ACTIVEROUTE: the open document carries no design model — "
                                    "widths and clearances come from the board's own rules, so "
                                    "open a .PcbDoc"));
            return Step::cancelled();
        }
        pcb::pcbDesignFromJson(design, classes, lib, matrix);

        const pcb::DrcReport drcBefore = pcb::runDrc(ctx.doc(), classes, lib, matrix);
        const QString digestBefore = queryjson::documentDigest(ctx.doc());
        const int undoBefore = ctx.doc().undoDepth();

        pcb::ActiveRouteReport rep;
        bool changed = false;
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("ACTIVEROUTE"));
            rep = pcb::activeRoute(ctx.doc(), options, classes, lib, matrix);
            // Only a bundle that came out WHOLE is journaled. A write pass that
            // failed half-way leaves segments in the document (the report says
            // so); committing them would make the caller's own promise — "one
            // undo, no half-bundle" — false.
            changed = rep.ok && rep.written && !rep.created.empty();
            if (changed)
                tx.commit();
            else
                tx.rollback(); // nothing written, or a refused bundle: no journal step
        }

        const pcb::DrcReport drcAfter = pcb::runDrc(ctx.doc(), classes, lib, matrix);
        const QString digestAfter = queryjson::documentDigest(ctx.doc());

        for (const QString& line : pcb::activeRouteToText(rep, QStringLiteral("the open board"))
                                       .split(QLatin1Char('\n')))
            ctx.info(line);

        ctx.info(QStringLiteral("  DRC         %1 violation(s) before → %2 after "
                                "(width %3/%4, clearance %5/%6; closest %7 mm)")
                     .arg(drcBefore.totalViolations())
                     .arg(drcAfter.totalViolations())
                     .arg(drcBefore.widthViolations)
                     .arg(drcAfter.widthViolations)
                     .arg(drcBefore.clearanceViolations)
                     .arg(drcAfter.clearanceViolations)
                     .arg(drcAfter.minClearance, 0, 'f', 4));
        if (changed) {
            if (drcAfter.totalViolations() > drcBefore.totalViolations())
                ctx.info(QStringLiteral("  WARNING: the bundle ADDED %1 violation(s) — this is a "
                                        "bug, run PCBDRC to name them")
                             .arg(drcAfter.totalViolations() - drcBefore.totalViolations()));
            else
                ctx.info(QStringLiteral("  the bundle introduced no DRC violation (%1 before, %2 "
                                        "after)")
                             .arg(drcBefore.totalViolations())
                             .arg(drcAfter.totalViolations()));
        }
        ctx.info(QStringLiteral("  document    %1 → %2  (%3)")
                     .arg(digestBefore.left(16),
                          changed ? digestAfter.left(16) : digestBefore.left(16),
                          changed ? QStringLiteral("one transaction 'ACTIVEROUTE': a single UNDO "
                                                   "restores the whole bundle")
                                  : QStringLiteral("unchanged — nothing was journaled")));
        ctx.info(QStringLiteral("  journal     %1 → %2 step(s)").arg(undoBefore).arg(ctx.doc().undoDepth()));

        if (!rep.ok)
            return Step::cancelled();
        return Step::done();
    }
};

} // namespace

void registerPcbActiveRouteCommands(CommandProcessor& p)
{
    p.registerCommand([] { return std::unique_ptr<Command>(new ActiverouteCommand()); });
}

} // namespace viki
