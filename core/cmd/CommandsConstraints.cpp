#include "CommandProcessor.h"

#include <cmath>

#include <QJsonObject>
#include <QStringList>
#include <QVector>

#include "doc/Annotations.h"
#include "doc/Entity.h"
#include "pcb/Connectivity.h"
#include "pcb/Constraints.h"
#include "pcb/RuleSets.h"

// SCHCONSTRAINT — a constraint stated ON THE SCHEMATIC, and PCBCONSTRAINT — the
// headless Constraint Manager that answers, for a net, which value is in force
// and WHERE IT COMES FROM (pcb/Constraints.h holds the model and the ladder).
//
//   SCHCONSTRAINT ADD <WIDTH|CLEARANCE> <NET|CLASS|COMPONENT> <target> <mm>
//   SCHCONSTRAINT LIST
//   SCHCONSTRAINT REMOVE <entity id>
//   SCHCONSTRAINT CLEAR
//
//   PCBCONSTRAINT [SHOW [NET <net>|CLASS <class>|COMPONENT <ref>|ALL] | LIST | CONFLICTS]
//
// A directive is an ordinary TextEntity the user can see, INSPECT, select and
// delete; its extra() bag carries sch.constraint* tags. Nothing is written into
// a .SchDoc — the directive lives in the document's own model, and the .vkd is
// the project, so saving and reopening carries it to the board side with no ECO
// and no transfer command.
namespace viki {
namespace {

// --------------------------------------------------------------- SCHCONSTRAINT

class SchconstraintCommand : public Command {
public:
    const char* name() const override { return "SCHCONSTRAINT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("SCHCONSTRAINT [ADD <WIDTH|CLEARANCE> "
                                         "<NET|CLASS|COMPONENT> <target> <mm> | LIST | "
                                         "REMOVE <entity id> | CLEAR] [blank = list]:"));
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

        QStringList args = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString verb = args.isEmpty() ? QStringLiteral("LIST") : args.takeFirst().toUpper();

        if (verb == QLatin1String("LIST")) {
            const pcb::SchConstraintSet set = pcb::harvestSchConstraints(ctx.doc());
            for (const QString& line :
                 pcb::constraintsToText(set, QStringLiteral("the open document"))
                     .split(QLatin1Char('\n')))
                ctx.info(line);
            return Step::done();
        }

        if (verb == QLatin1String("ADD"))
            return add(ctx, args);

        if (verb == QLatin1String("REMOVE")) {
            if (args.isEmpty()) {
                ctx.info(QStringLiteral("SCHCONSTRAINT REMOVE: give the entity id (SCHCONSTRAINT "
                                        "LIST prints it)"));
                return Step::cancelled();
            }
            bool ok = false;
            const EntityId id = args.first().toLongLong(&ok);
            const Entity* e = ok ? ctx.doc().entity(id) : nullptr;
            if (!e || pcb::constraintKind(e->extra().value(QLatin1String(pcb::kConstraintTag))
                                              .toString())
                              .isEmpty()) {
                ctx.info(QStringLiteral("SCHCONSTRAINT REMOVE: entity '%1' is not a constraint "
                                        "directive").arg(args.first()));
                return Step::cancelled();
            }
            TransactionScope tx(ctx.doc(), QStringLiteral("SCHCONSTRAINT REMOVE"));
            ctx.doc().removeEntity(id);
            tx.commit();
            ctx.info(QStringLiteral("SCHCONSTRAINT REMOVE: entity %1 removed; %2 directive(s) "
                                    "left")
                         .arg(id)
                         .arg(pcb::harvestSchConstraints(ctx.doc()).size()));
            return Step::done();
        }

        if (verb == QLatin1String("CLEAR")) {
            const pcb::SchConstraintSet set = pcb::harvestSchConstraints(ctx.doc());
            if (set.empty()) {
                ctx.info(QStringLiteral("SCHCONSTRAINT CLEAR: the document states no directive"));
                return Step::cancelled();
            }
            TransactionScope tx(ctx.doc(), QStringLiteral("SCHCONSTRAINT CLEAR"));
            for (const pcb::SchConstraint& c : set.items)
                ctx.doc().removeEntity(c.entity);
            tx.commit();
            ctx.info(QStringLiteral("SCHCONSTRAINT CLEAR: %1 directive(s) removed").arg(set.size()));
            return Step::done();
        }

        ctx.info(QStringLiteral("SCHCONSTRAINT: '%1' is not a verb — ADD, LIST, REMOVE, CLEAR")
                     .arg(verb));
        return Step::cancelled();
    }

private:
    static Step add(CommandContext& ctx, const QStringList& args)
    {
        if (args.size() < 4) {
            ctx.info(QStringLiteral("SCHCONSTRAINT ADD: give <WIDTH|CLEARANCE> "
                                    "<NET|CLASS|COMPONENT> <target> <mm>, e.g. "
                                    "SCHCONSTRAINT ADD WIDTH NET +3V3 0.30"));
            return Step::cancelled();
        }
        const QString kind = pcb::constraintKind(args.at(0));
        if (kind.isEmpty()) {
            ctx.info(QStringLiteral("SCHCONSTRAINT ADD: '%1' is not a constraint kind this model "
                                    "carries — WIDTH, CLEARANCE").arg(args.at(0)));
            return Step::cancelled();
        }
        QString targetKind = args.at(1).toLower();
        if (targetKind != QLatin1String("net") && targetKind != QLatin1String("class")
            && targetKind != QLatin1String("component")) {
            ctx.info(QStringLiteral("SCHCONSTRAINT ADD: '%1' is not a target — NET, CLASS, "
                                    "COMPONENT").arg(args.at(1)));
            return Step::cancelled();
        }
        // The target may be several tokens (a net name with a space never happens
        // on these boards, but the last token is the value, so read from the end).
        const QString valueText = args.last();
        bool ok = false;
        const double mm = valueText.toDouble(&ok);
        if (!ok || mm <= 0.0) {
            ctx.info(QStringLiteral("SCHCONSTRAINT ADD: '%1' is not a distance > 0 mm")
                         .arg(valueText));
            return Step::cancelled();
        }
        QStringList targetParts = args.mid(2, args.size() - 3);
        const QString target = targetParts.join(QLatin1Char(' ')).trimmed();
        if (target.isEmpty()) {
            ctx.info(QStringLiteral("SCHCONSTRAINT ADD: give the net, class or component the "
                                    "directive is about"));
            return Step::cancelled();
        }

        // Re-stating the same (kind, target) replaces the value instead of piling
        // up two directives that would then tie: the user edited one statement.
        const pcb::SchConstraintSet before = pcb::harvestSchConstraints(ctx.doc());
        QString replaced;
        TransactionScope tx(ctx.doc(), QStringLiteral("SCHCONSTRAINT ADD"));
        for (const pcb::SchConstraint& c : before.items) {
            if (c.kind == kind && c.targetKind == targetKind && c.target == target) {
                ctx.doc().removeEntity(c.entity);
                replaced = QStringLiteral(" (replacing entity %1)").arg(c.entity);
            }
        }
        const int index = int(before.size());
        auto t = std::make_unique<TextEntity>(Vec2d{0.0, -4.0 * double(index + 1)}, 2.0, 0.0,
                                              QString());
        t->setText(QStringLiteral("%1 %2 %3 >= %4 mm")
                       .arg(kind.toUpper(), targetKind.toUpper(), target)
                       .arg(mm, 0, 'f', 2));
        t->setExtraValue(QLatin1String(pcb::kConstraintTag), kind);
        t->setExtraValue(QLatin1String(pcb::kConstraintTargetTag), targetKind);
        t->setExtraValue(QLatin1String(pcb::kConstraintNameTag), target);
        t->setExtraValue(QLatin1String(pcb::kConstraintMmTag), mm);
        const EntityId id = ctx.doc().addEntity(std::move(t));
        tx.commit();

        ctx.info(QStringLiteral("SCHCONSTRAINT ADD: %1 on %2 %3 = %4 mm as entity %5%6")
                     .arg(kind, targetKind, target)
                     .arg(mm, 0, 'f', 4)
                     .arg(id)
                     .arg(replaced));
        ctx.info(QStringLiteral("  carried by the document: it reaches the board side on "
                                "save/open, no ECO, and no .SchDoc is written"));
        const pcb::SchConstraintSet after = pcb::harvestSchConstraints(ctx.doc());
        ctx.info(QStringLiteral("  the document now states %1 directive(s)").arg(after.size()));
        return Step::done();
    }
};

// --------------------------------------------------------------- PCBCONSTRAINT

class PcbconstraintCommand : public Command {
public:
    const char* name() const override { return "PCBCONSTRAINT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Text,
            QStringLiteral("PCBCONSTRAINT [SHOW [NET <net>|CLASS <class>|COMPONENT <ref>|ALL] | "
                           "LIST | CONFLICTS] [blank = LIST]:"));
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

        QStringList args = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString verb = args.isEmpty() ? QStringLiteral("LIST") : args.takeFirst().toUpper();

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        const QJsonObject design = ctx.doc().pcbDesign();
        if (!design.isEmpty())
            pcb::pcbDesignFromJson(design, classes, lib);

        const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(ctx.doc());

        if (verb == QLatin1String("LIST")) {
            for (const QString& line :
                 pcb::constraintsToText(sch, QStringLiteral("the open document"))
                     .split(QLatin1Char('\n')))
                ctx.info(line);
            ctx.info(QStringLiteral("  board side: %1 rule(s) in %2 applied set(s)")
                         .arg(lib.ruleCount(true))
                         .arg(lib.appliedCount()));
            return Step::done();
        }

        if (verb == QLatin1String("SHOW")) {
            const QString what = args.isEmpty() ? QStringLiteral("ALL") : args.takeFirst().toUpper();
            const QString target = args.join(QLatin1Char(' '));
            if (what == QLatin1String("ALL"))
                return showNets(ctx, classes, lib, sch, netNames(ctx, sch));
            if (what == QLatin1String("NET")) {
                if (target.isEmpty()) {
                    ctx.info(QStringLiteral("PCBCONSTRAINT SHOW NET: give a net name"));
                    return Step::cancelled();
                }
                showOne(ctx, classes, lib, sch, QStringLiteral("net"), target);
                return Step::done();
            }
            if (what == QLatin1String("CLASS")) {
                if (target.isEmpty()) {
                    ctx.info(QStringLiteral("PCBCONSTRAINT SHOW CLASS: give a net class name"));
                    return Step::cancelled();
                }
                showOne(ctx, classes, lib, sch, QStringLiteral("class"), target);
                return Step::done();
            }
            if (what == QLatin1String("COMPONENT")) {
                if (target.isEmpty()) {
                    ctx.info(QStringLiteral("PCBCONSTRAINT SHOW COMPONENT: give a designator"));
                    return Step::cancelled();
                }
                showOne(ctx, classes, lib, sch, QStringLiteral("component"), target);
                return Step::done();
            }
            ctx.info(QStringLiteral("PCBCONSTRAINT SHOW: '%1' is not a subject — NET, CLASS, "
                                    "COMPONENT, ALL").arg(what));
            return Step::cancelled();
        }

        if (verb == QLatin1String("CONFLICTS")) {
            int found = 0;
            for (const QString& net : netNames(ctx, sch)) {
                const QVector<pcb::EffectiveConstraint> ecs = resolveFor(classes, lib, sch, net);
                QStringList lines;
                for (const pcb::EffectiveConstraint& ec : ecs)
                    if (ec.conflict)
                        lines << pcb::effectiveToText(ec, QStringLiteral("    "));
                if (lines.isEmpty())
                    continue;
                found += 1;
                ctx.info(QStringLiteral("conflict on net %1").arg(net));
                for (const QString& l : lines)
                    ctx.info(l);
            }
            if (found == 0)
                ctx.info(QStringLiteral("PCBCONSTRAINT CONFLICTS: none — the schematic and the "
                                        "board agree (or only one of them speaks)"));
            else
                ctx.info(QStringLiteral("  %1 subject(s) in conflict").arg(found));
            return Step::done();
        }

        ctx.info(QStringLiteral("PCBCONSTRAINT: '%1' is not a verb — SHOW, LIST, CONFLICTS")
                     .arg(verb));
        return Step::cancelled();
    }

private:
    // Every net the report has a reason to look at: the board's own nets (read
    // from the pcb.* tags) and every net a directive claims. Sorted, deduped.
    static QStringList netNames(CommandContext& ctx, const pcb::SchConstraintSet& sch)
    {
        QStringList out;
        const pcb::Connectivity board = pcb::buildConnectivity(ctx.doc());
        for (const auto& n : board.nets) {
            if (!n.name.isEmpty() && !out.contains(n.name))
                out << n.name;
        }
        for (const pcb::SchConstraint& c : sch.items) {
            if (c.targetKind == QLatin1String("net") && !out.contains(c.target))
                out << c.target;
        }
        out.sort();
        return out;
    }

    static QVector<pcb::EffectiveConstraint> resolveFor(const pcb::NetClassSet& classes,
                                                         const pcb::RuleLibrary& lib,
                                                         const pcb::SchConstraintSet& sch,
                                                         const QString& net)
    {
        pcb::ScopeSubject s;
        s.net = net;
        s.netClass = classes.resolveNet(net).className;
        s.isTrack = true;
        QVector<pcb::EffectiveConstraint> out;
        for (const QString& kind : {QStringLiteral("width"), QStringLiteral("clearance")})
            out << pcb::resolveConstraint(sch, lib, classes, kind, s);
        return out;
    }

    static void showOne(CommandContext& ctx, const pcb::NetClassSet& classes,
                        const pcb::RuleLibrary& lib, const pcb::SchConstraintSet& sch,
                        const QString& what, const QString& target)
    {
        pcb::ScopeSubject s;
        if (what == QLatin1String("net")) {
            s.net = target;
            s.netClass = classes.resolveNet(target).className;
            s.isTrack = true;
        } else if (what == QLatin1String("class")) {
            s.netClass = target;
        } else {
            s.component = target;
            s.isComponent = true;
            s.isPad = true;
        }

        QString subject;
        if (what == QLatin1String("net")) {
            subject = QStringLiteral("net %1").arg(target);
            if (!s.netClass.isEmpty())
                subject += QStringLiteral(" (class: %1)").arg(s.netClass);
            else if (!classes.empty())
                subject += QStringLiteral(" (no user net class)");
        } else if (what == QLatin1String("class")) {
            subject = QStringLiteral("net class %1").arg(target);
        } else {
            subject = QStringLiteral("component %1").arg(target);
        }

        ctx.info(QStringLiteral("Constraint Manager — %1").arg(subject));
        const QStringList kinds{QStringLiteral("width"), QStringLiteral("clearance")};
        for (const QString& kind : kinds) {
            const pcb::EffectiveConstraint ec =
                pcb::resolveConstraint(sch, lib, classes, kind, s);
            for (const QString& line : pcb::effectiveToText(ec))
                ctx.info(line);
            // Named directives that spoke, so the origin is never a mystery.
            const auto claims = sch.forSubject(kind, s.net, s.netClass, s.component);
            for (const pcb::SchConstraint* c : claims) {
                ctx.info(QStringLiteral("    stated on the schematic: %1").arg(c->text()));
                if (!c->label.isEmpty())
                    ctx.info(QStringLiteral("      reads \"%1\"").arg(c->label));
            }
            if (claims.empty() && !ec.found)
                ctx.info(QStringLiteral("    stated on the schematic: none"));
        }
    }

    static Step showNets(CommandContext& ctx, const pcb::NetClassSet& classes,
                         const pcb::RuleLibrary& lib, const pcb::SchConstraintSet& sch,
                         const QStringList& nets)
    {
        if (nets.isEmpty()) {
            ctx.info(QStringLiteral("PCBCONSTRAINT SHOW ALL: no net is named by the board or by "
                                    "a directive"));
            return Step::cancelled();
        }
        int conflicts = 0;
        int fromSchema = 0;
        for (const QString& net : nets) {
            const QVector<pcb::EffectiveConstraint> ecs = resolveFor(classes, lib, sch, net);
            QStringList block;
            for (const pcb::EffectiveConstraint& ec : ecs) {
                if (ec.conflict)
                    conflicts += 1;
                if (ec.found && ec.origin == pcb::ConstraintOrigin::Schema)
                    fromSchema += 1;
                block << pcb::effectiveToText(ec);
            }
            ctx.info(QStringLiteral("%1").arg(net));
            for (const QString& line : block)
                ctx.info(line);
        }
        ctx.info(QStringLiteral("  %1 net(s): %2 constraint(s) in force from the schematic, "
                                "%3 conflict(s)")
                     .arg(nets.size())
                     .arg(fromSchema)
                     .arg(conflicts));
        return Step::done();
    }
};

std::unique_ptr<Command> makeSchconstraint() { return std::make_unique<SchconstraintCommand>(); }
std::unique_ptr<Command> makePcbconstraint() { return std::make_unique<PcbconstraintCommand>(); }

} // namespace

void registerConstraintCommands(CommandProcessor& p)
{
    p.registerCommand(&makeSchconstraint);
    p.registerCommand(&makePcbconstraint);
}

} // namespace viki
