#include "CommandProcessor.h"

#include <algorithm>

#include "pcb/Constraints.h"
#include "pcb/EffectiveRules.h"
#include "pcb/RuleEdit.h"

// ---------------------------------------------------------------- PCBRULE / PCBCLASS
//
// The command-line face of the Board Setup panel and of the rules inspector, so
// the two can be compared line by line and so that an agent can do everything a
// user can:
//
//   PCBRULE                              the model in one screen + the design digest
//   PCBRULE LIST [<kind>]                every rule: set, priority, enabled, params
//   PCBRULE SET <set> <rule> <param> <value>
//                                        one parameter, in a transaction
//   PCBRULE ENABLE|DISABLE <set> <rule>  one flag, in a transaction
//   PCBRULE PRIORITY <set> <n>           a set's global priority, in a transaction
//   PCBRULE INSPECT NET <net> [LAYER <n>]
//   PCBRULE INSPECT PAD <designator>.<pad>
//                                        the ordered rows of the inspector, and
//                                        the subject the PANEL now shows
//   PCBRULE DIGEST                       the design model's sha256
//
//   PCBCLASS [LIST]                      every class with its members
//   PCBCLASS ADD <class> <member>        in a transaction
//   PCBCLASS REMOVE <class> <member>     in a transaction
//
// Names with spaces (rule names like "Width 1") are QUOTED: the tokenizer below
// honours double quotes, so `PCBRULE SET "altium-import" "Width 1" MINLIMIT
// 0.25mm` is one unambiguous command. Every mutation opens ONE transaction and
// persists the model through Document::setPcbDesign, which journals the whole
// blob as one Change::Design — so a single UNDO puts the document back, digest
// included. Nothing here resolves a rule: the rows and the winner come from
// pcb/EffectiveRules.h, i.e. from RuleLibrary::resolve (M5a) and
// resolveConstraint (M5c).

namespace viki {
namespace {

// Space-separated words, with "double quoted" runs kept whole. A trailing
// backslash escapes a quote; nothing else is special.
QStringList splitQuoted(const QString& text)
{
    QStringList out;
    QString cur;
    bool inQuote = false;
    bool any = false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (c == QLatin1Char('"')) {
            inQuote = !inQuote;
            any = true;
            continue;
        }
        if (!inQuote && c.isSpace()) {
            if (any || !cur.isEmpty()) {
                out.append(cur);
                cur.clear();
                any = false;
            }
            continue;
        }
        cur.append(c);
    }
    if (any || !cur.isEmpty())
        out.append(cur);
    return out;
}

bool loadModel(CommandContext& ctx, pcb::NetClassSet& classes, pcb::RuleLibrary& lib,
               pcb::ClearanceMatrix& matrix, bool complain)
{
    const QJsonObject design = ctx.doc().pcbDesign();
    if (design.isEmpty()) {
        if (complain)
            ctx.info(QStringLiteral("this document carries no design model — open a .PcbDoc "
                                    "(the importer attaches classes, rules and the matrix)"));
        return false;
    }
    pcb::pcbDesignFromJson(design, classes, lib, matrix);
    return true;
}

void storeModel(CommandContext& ctx, const pcb::NetClassSet& classes,
                const pcb::RuleLibrary& lib, const pcb::ClearanceMatrix& matrix)
{
    ctx.doc().setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));
}

QString formatMm(double mm) { return QStringLiteral("%1 mm").arg(mm, 0, 'f', 4); }

// The one-line-per-kind answer, the same words in the panel and in the log.
void printRows(CommandContext& ctx, const std::vector<pcb::EffectiveRuleRow>& rows,
               const QStringList& kinds)
{
    for (const QString& kind : kinds) {
        int eligible = 0;
        for (const pcb::EffectiveRuleRow& r : rows)
            if (r.kind == kind && r.eligible)
                ++eligible;
        ctx.info(QStringLiteral("  %1 — %2 row(s), %3 in force on this subject:")
                     .arg(kind)
                     .arg(int(std::count_if(rows.begin(), rows.end(),
                                            [&kind](const pcb::EffectiveRuleRow& r) {
                                                return r.kind == kind;
                                            })))
                     .arg(eligible));
        int n = 0;
        for (const pcb::EffectiveRuleRow& r : rows) {
            if (r.kind != kind)
                continue;
            ++n;
            QString line = QStringLiteral("    %1. [%2] %3").arg(n).arg(pcb::ruleOriginName(r.origin),
                                                                       r.originText);
            if (!r.scope.isEmpty())
                line += QStringLiteral(" · scope %1").arg(r.scope);
            line += QStringLiteral(" · rank %1").arg(r.rank);
            if (!r.value.isEmpty())
                line += QStringLiteral(" · %1").arg(r.value);
            if (!r.note.isEmpty())
                line += QStringLiteral(" · %1").arg(r.note);
            if (r.winner)
                line += QStringLiteral(" · WINNER");
            if (r.conflict)
                line += QStringLiteral(" · CONFLICT");
            ctx.info(line);
        }
        ctx.info(QStringLiteral("    → %1").arg(pcb::effectiveRowSummary(rows, kind)));
    }
}

// Resolves the subject of an INSPECT and remembers it for the panel.
bool inspectSubject(CommandContext& ctx, const QStringList& args)
{
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    if (!loadModel(ctx, classes, lib, matrix, true))
        return false;

    int layer = 0;
    QStringList rest = args;
    for (int i = 0; i + 1 < rest.size(); ++i) {
        if (rest.at(i).compare(QLatin1String("LAYER"), Qt::CaseInsensitive) == 0) {
            layer = rest.at(i + 1).toInt();
            rest.removeAt(i + 1);
            rest.removeAt(i);
            break;
        }
    }
    if (rest.isEmpty()) {
        ctx.info(QStringLiteral("PCBRULE INSPECT: give NET <net> or PAD <designator>.<pad>"));
        return false;
    }

    pcb::RuleInspection subject;
    subject.layer = layer;
    const QString what = rest.first().toUpper();
    if (what == QLatin1String("PAD")) {
        const QString ref = rest.mid(1).join(QLatin1Char(' '));
        const int dot = int(ref.lastIndexOf(QLatin1Char('.')));
        if (dot <= 0) {
            ctx.info(QStringLiteral("PCBRULE INSPECT PAD: give <designator>.<pad>, e.g. U1.14"));
            return false;
        }
        // The pad's net and layer come from the DRAWING, never from the question.
        const QString comp = ref.left(dot);
        const QString pad = ref.mid(dot + 1);
        bool found = false;
        for (EntityId id : ctx.doc().drawOrder()) {
            const Entity* e = ctx.doc().entity(id);
            if (!e)
                continue;
            const QJsonObject& x = e->extra();
            if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
                continue;
            if (x.value(QStringLiteral("pcb.comp")).toString() != comp
                || x.value(QStringLiteral("pcb.pad")).toString() != pad)
                continue;
            subject.net = x.value(QStringLiteral("pcb.net")).toString();
            const int padLayer = x.value(QStringLiteral("pcb.layer")).toInt();
            if (layer == 0 && padLayer != 74)
                subject.layer = padLayer;
            found = true;
            break;
        }
        if (!found) {
            ctx.info(QStringLiteral("PCBRULE INSPECT: no pad %1.%2 in the open document")
                         .arg(comp, pad));
            return false;
        }
        subject.isPad = true;
        subject.component = comp;
        subject.pad = pad;
        ctx.info(QStringLiteral("Pad %1.%2 — net '%3'").arg(comp, pad, subject.net));
    } else if (what == QLatin1String("NET")) {
        const QString net = rest.mid(1).join(QLatin1Char(' '));
        if (net.isEmpty()) {
            ctx.info(QStringLiteral("PCBRULE INSPECT NET: give a net name"));
            return false;
        }
        subject.net = net;
        ctx.info(layer > 0 ? QStringLiteral("Net '%1' — layer %2").arg(net).arg(layer)
                           : QStringLiteral("Net '%1'").arg(net));
    } else {
        ctx.info(QStringLiteral("PCBRULE INSPECT: '%1' is not a subject — NET or PAD").arg(rest.first()));
        return false;
    }

    const pcb::NetClassResolution cr = classes.resolveNet(subject.net);
    if (cr.ambiguous)
        ctx.info(QStringLiteral("  class: AMBIGUOUS — claimed by %1")
                     .arg(cr.candidates.join(QStringLiteral(", "))));
    else if (cr.className.isEmpty())
        ctx.info(QStringLiteral("  class: none (no net class lists this net)"));
    else
        ctx.info(QStringLiteral("  class: '%1' (%2)")
                     .arg(cr.className,
                          cr.viaSuperClass ? QStringLiteral("built-in catch-all, no user class "
                                                            "claims it")
                                           : QStringLiteral("user net class")));

    subject.active = true;
    subject.source = QStringLiteral("PCBRULE INSPECT");
    ctx.ruleInspection() = subject;

    const pcb::ScopeSubject a = subject.subjectFor(classes);
    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(ctx.doc());
    const QStringList kinds = pcb::inspectorKinds(a.isPad);
    const std::vector<pcb::EffectiveRuleRow> rows =
        pcb::effectiveRuleRows(classes, lib, sch, a, pcb::ScopeSubject());
    printRows(ctx, rows, kinds);
    ctx.info(QStringLiteral("  design sha256 %1")
                 .arg(pcb::designHash(classes, lib, matrix).left(16)));
    return true;
}

// ------------------------------------------------------------------------ PCBRULE

class PcbruleCommand : public Command {
public:
    const char* name() const override { return "PCBRULE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBRULE [LIST [<kind>] | SET <set> <rule> <param> "
                                         "<value> | ENABLE|DISABLE <set> <rule> | PRIORITY <set> "
                                         "<n> | INSPECT NET <net>|PAD <ref>.<pad> [LAYER <n>] | "
                                         "DIGEST] [blank = the model in one screen]:"));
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

        QStringList args = splitQuoted(text);
        const QString verb = args.isEmpty() ? QStringLiteral("SUMMARY") : args.takeFirst().toUpper();

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        if (verb == QLatin1String("SET") || verb == QLatin1String("ENABLE")
            || verb == QLatin1String("DISABLE") || verb == QLatin1String("PRIORITY"))
            return mutate(ctx, verb, args);
        if (verb == QLatin1String("INSPECT"))
            return inspectSubject(ctx, args) ? Step::done() : Step::cancelled();
        if (!loadModel(ctx, classes, lib, matrix, true))
            return Step::cancelled();

        if (verb == QLatin1String("DIGEST")) {
            ctx.info(QStringLiteral("  design sha256 %1")
                         .arg(pcb::designHash(classes, lib, matrix)));
            return Step::done();
        }
        if (verb == QLatin1String("LIST"))
            return list(ctx, classes, lib, matrix, args);

        // blank / SUMMARY
        ctx.info(QStringLiteral("Design model — %1 class(es), %2 rule set(s), %3 rule(s) in "
                                "force, %4 matrix entr(ies)")
                     .arg(classes.size())
                     .arg(lib.size())
                     .arg(lib.ruleCount(true))
                     .arg(matrix.size()));
        for (const pcb::RuleSet& s : lib.sets)
            ctx.info(QStringLiteral("  '%1' priority %2 %3 · %4 rule(s)")
                         .arg(s.name)
                         .arg(s.priority)
                         .arg(s.applied ? QStringLiteral("applied") : QStringLiteral("STAGED"))
                         .arg(s.rules.size()));
        ctx.info(QStringLiteral("  design sha256 %1")
                     .arg(pcb::designHash(classes, lib, matrix).left(16)));
        return Step::done();
    }

private:
    static Step mutate(CommandContext& ctx, const QString& verb, const QStringList& args)
    {
        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        if (!loadModel(ctx, classes, lib, matrix, true))
            return Step::cancelled();

        const QString before = pcb::designHash(classes, lib, matrix);

        if (verb == QLatin1String("PRIORITY")) {
            if (args.size() < 2) {
                ctx.info(QStringLiteral("PCBRULE PRIORITY: give <set> <n> (1 = highest)"));
                return Step::cancelled();
            }
            bool ok = false;
            const int prio = args.at(1).toInt(&ok);
            if (!ok) {
                ctx.info(QStringLiteral("PCBRULE PRIORITY: '%1' is not a number").arg(args.at(1)));
                return Step::cancelled();
            }
            const pcb::RuleSet* was = lib.byName(args.first());
            const int oldPriority = was ? was->priority : 0;
            QString error;
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBRULE PRIORITY"));
            if (!pcb::setSetPriority(lib, args.first(), prio, &error)) {
                ctx.info(QStringLiteral("PCBRULE PRIORITY: %1").arg(error));
                return Step::cancelled();
            }
            storeModel(ctx, classes, lib, matrix);
            tx.commit();
            ctx.info(QStringLiteral("PCBRULE PRIORITY: set '%1' %2 → %3 (1 = highest)")
                         .arg(args.first())
                         .arg(oldPriority)
                         .arg(prio));
            ctx.info(QStringLiteral("  design sha256 %1 → %2")
                         .arg(before.left(16), pcb::designHash(classes, lib, matrix).left(16)));
            return Step::done();
        }

        if (verb == QLatin1String("SET")) {
            if (args.size() < 4) {
                ctx.info(QStringLiteral("PCBRULE SET: give <set> <rule> <param> <value> "
                                        "(quote names with spaces)"));
                return Step::cancelled();
            }
            const QString set = args.at(0);
            const QString rule = args.at(1);
            const QString param = args.at(2);
            const QString value = args.mid(3).join(QLatin1Char(' '));
            QString beforeRaw;
            QString error;
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBRULE SET"));
            if (!pcb::setRuleParam(lib, set, rule, param, value, &error, &beforeRaw)) {
                ctx.info(QStringLiteral("PCBRULE SET: %1").arg(error));
                return Step::cancelled();
            }
            storeModel(ctx, classes, lib, matrix);
            tx.commit();
            const pcb::RuleSet* s = lib.byName(set);
            const pcb::DesignRule* r = s ? s->rules.byName(rule) : nullptr;
            const pcb::RuleParam* p = r ? r->param(param) : nullptr;
            ctx.info(QStringLiteral("PCBRULE SET: '%1' %2 = '%3' → '%4'%5")
                         .arg(rule, p ? p->name : param, beforeRaw,
                              p ? p->raw : value,
                              p && p->isLength ? QStringLiteral(" (%1)").arg(formatMm(p->mm))
                                               : QString()));
            ctx.info(QStringLiteral("  design sha256 %1 → %2 — one UNDO puts it back")
                         .arg(before.left(16), pcb::designHash(classes, lib, matrix).left(16)));
            return Step::done();
        }

        // ENABLE / DISABLE
        if (args.size() < 2) {
            ctx.info(QStringLiteral("PCBRULE %1: give <set> <rule>").arg(verb));
            return Step::cancelled();
        }
        const bool on = verb == QLatin1String("ENABLE");
        QString error;
        TransactionScope tx(ctx.doc(), QStringLiteral("PCBRULE %1").arg(verb));
        if (!pcb::setRuleEnabled(lib, args.at(0), args.at(1), on, &error)) {
            ctx.info(QStringLiteral("PCBRULE %1: %2").arg(verb, error));
            return Step::cancelled();
        }
        storeModel(ctx, classes, lib, matrix);
        tx.commit();
        ctx.info(QStringLiteral("PCBRULE %1: rule '%2' of set '%3' is %4")
                     .arg(verb, args.at(1), args.at(0),
                          on ? QStringLiteral("enabled") : QStringLiteral("disabled")));
        return Step::done();
    }

    static Step list(CommandContext& ctx, const pcb::NetClassSet& classes,
                     const pcb::RuleLibrary& lib, const pcb::ClearanceMatrix& matrix,
                     const QStringList& args)
    {
        const QString kind = args.isEmpty() ? QString() : args.first();
        int shown = 0;
        for (const pcb::RuleSet& s : lib.sets) {
            for (const pcb::DesignRule& r : s.rules.rules) {
                if (!kind.isEmpty() && r.kind.compare(kind, Qt::CaseInsensitive) != 0)
                    continue;
                QStringList params;
                for (const pcb::RuleParam& p : r.params) {
                    if (params.size() >= 4) {
                        params.append(QStringLiteral("…"));
                        break;
                    }
                    params.append(QStringLiteral("%1=%2").arg(p.name, p.raw));
                }
                ctx.info(QStringLiteral("  [%1] '%2' %3 priority %4 %5 · %6")
                             .arg(s.name, r.name, r.kind)
                             .arg(r.priority)
                             .arg(r.enabled ? QStringLiteral("enabled") : QStringLiteral("DISABLED"))
                             .arg(params.join(QLatin1Char(' '))));
                ++shown;
            }
        }
        ctx.info(QStringLiteral("  %1 rule(s)%2 · design sha256 %3")
                     .arg(shown)
                     .arg(kind.isEmpty() ? QString() : QStringLiteral(" of kind %1").arg(kind))
                     .arg(pcb::designHash(classes, lib, matrix).left(16)));
        return Step::done();
    }
};

// ----------------------------------------------------------------------- PCBCLASS

class PcbclassCommand : public Command {
public:
    const char* name() const override { return "PCBCLASS"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBCLASS [LIST | ADD <class> <member> | REMOVE <class> "
                                         "<member>] [blank = LIST]:"));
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

        QStringList args = splitQuoted(text);
        const QString verb = args.isEmpty() ? QStringLiteral("LIST") : args.takeFirst().toUpper();

        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        if (!loadModel(ctx, classes, lib, matrix, true))
            return Step::cancelled();

        if (verb == QLatin1String("ADD") || verb == QLatin1String("REMOVE")) {
            if (args.size() < 2) {
                ctx.info(QStringLiteral("PCBCLASS %1: give <class> <member>").arg(verb));
                return Step::cancelled();
            }
            const QString before = pcb::designHash(classes, lib, matrix);
            QString error;
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBCLASS %1").arg(verb));
            const bool ok = verb == QLatin1String("ADD")
                                ? pcb::addClassMember(classes, args.at(0), args.at(1), &error)
                                : pcb::removeClassMember(classes, args.at(0), args.at(1), &error);
            if (!ok) {
                ctx.info(QStringLiteral("PCBCLASS %1: %2").arg(verb, error));
                return Step::cancelled();
            }
            storeModel(ctx, classes, lib, matrix);
            tx.commit();
            const pcb::NetClass* c = classes.byName(args.at(0));
            ctx.info(QStringLiteral("PCBCLASS %1: '%2' %3 class '%4' — now %5 member(s)")
                         .arg(verb, args.at(1),
                              verb == QLatin1String("ADD") ? QStringLiteral("added to")
                                                           : QStringLiteral("removed from"),
                              args.at(0))
                         .arg(c ? int(c->members.size()) : 0));
            ctx.info(QStringLiteral("  design sha256 %1 → %2 — one UNDO puts it back")
                         .arg(before.left(16), pcb::designHash(classes, lib, matrix).left(16)));
            return Step::done();
        }

        if (verb != QLatin1String("LIST")) {
            ctx.info(QStringLiteral("PCBCLASS: '%1' is not a verb — LIST, ADD, REMOVE").arg(verb));
            return Step::cancelled();
        }

        for (const pcb::ClassKind kind :
             {pcb::ClassKind::Net, pcb::ClassKind::Component, pcb::ClassKind::Pad,
              pcb::ClassKind::Layer, pcb::ClassKind::FromTo,
              pcb::ClassKind::DifferentialPair, pcb::ClassKind::Polygon,
              pcb::ClassKind::Unknown}) {
            for (const QString& name : classes.names(kind)) {
                const pcb::NetClass* c = classes.byName(name);
                if (!c)
                    continue;
                QStringList members;
                for (const QString& m : c->members) {
                    if (members.size() >= 8) {
                        members.append(QStringLiteral("… %1 more")
                                           .arg(int(c->members.size()) - 8));
                        break;
                    }
                    members.append(m);
                }
                ctx.info(QStringLiteral("  %1 '%2' [%3] · %4 member(s): %5")
                             .arg(pcb::classKindName(kind), name,
                                  c->superClass ? QStringLiteral("built-in")
                                                : (c->autoGenerated ? QStringLiteral("auto")
                                                                    : QStringLiteral("user")))
                             .arg(c->members.size())
                             .arg(members.join(QStringLiteral(", "))));
            }
        }
        ctx.info(QStringLiteral("  %1 class(es) · design sha256 %2")
                     .arg(classes.size())
                     .arg(pcb::designHash(classes, lib, matrix).left(16)));
        return Step::done();
    }
};

std::unique_ptr<Command> makePcbrule() { return std::make_unique<PcbruleCommand>(); }
std::unique_ptr<Command> makePcbclass() { return std::make_unique<PcbclassCommand>(); }

} // namespace

void registerPcbRulesCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbrule);
    p.registerCommand(&makePcbclass);
}

} // namespace viki
