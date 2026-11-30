#include "pcb/EffectiveRules.h"

#include <algorithm>

namespace viki {
namespace pcb {

namespace {

// A row's value, read the way the kind stores it: Width carries MINLIMIT,
// Clearance carries GAP, anything else shows its first length parameter. A
// value the rule does not carry stays empty — no number is invented.
QString rowValue(const DesignRule& rule, const QString& kind)
{
    QString param = constraintRuleParam(constraintKind(kind));
    if (param.isEmpty() || !rule.param(param)) {
        param.clear();
        for (const RuleParam& p : rule.params) {
            if (p.isLength) {
                param = p.name;
                break;
            }
        }
    }
    if (param.isEmpty())
        return QString();
    const RuleParam* p = rule.param(param);
    if (!p)
        return QString();
    return p->isLength ? QStringLiteral("%1 mm").arg(p->mm, 0, 'f', 4) : p->raw;
}

// "InNet('+3V3') / All" — the scopes as the file spells them.
QString rowScope(const DesignRule& rule)
{
    const QString a = rule.scope1.trimmed().isEmpty() ? QStringLiteral("All") : rule.scope1;
    const QString b = rule.scope2.trimmed().isEmpty() ? QStringLiteral("All") : rule.scope2;
    return a == b ? a : QStringLiteral("%1 / %2").arg(a, b);
}

// Does this rule apply THROUGH the subject's net class? That is the third
// origin the inspector names: not a rule of its own, a pcb rule whose claim is
// the class the net belongs to.
bool viaNetClass(const DesignRule& rule, const ScopeSubject& a)
{
    if (a.netClass.isEmpty())
        return false;
    const auto names = [&a](const QString& expr) {
        return expr.contains(QLatin1String("InNetClass("), Qt::CaseInsensitive)
               && expr.contains(a.netClass, Qt::CaseInsensitive);
    };
    return names(rule.scope1) || names(rule.scope2);
}

} // namespace

QString ruleOriginName(RuleOrigin o)
{
    switch (o) {
    case RuleOrigin::PcbRule:
        return QStringLiteral("pcb");
    case RuleOrigin::NetClass:
        return QStringLiteral("class");
    case RuleOrigin::Schematic:
        return QStringLiteral("schema");
    }
    return QStringLiteral("pcb");
}

QStringList inspectorKinds(bool isPad)
{
    // The same list PCBRULES resolves, in the same order, so a screenshot and a
    // command line cannot disagree about what "the rules that apply" means.
    QStringList kinds{QStringLiteral("Clearance"), QStringLiteral("Width")};
    if (isPad)
        kinds.append(QStringLiteral("PolygonConnect"));
    return kinds;
}

std::vector<EffectiveRuleRow> effectiveRuleRows(const NetClassSet& classes, const RuleLibrary& lib,
                                                const SchConstraintSet& sch, const QString& kind,
                                                const ScopeSubject& a, const ScopeSubject& b)
{
    (void)classes; // the subject already carries its resolved class
    std::vector<EffectiveRuleRow> rows;

    // ---- the board's own rules, one row per rule of the kind
    const RuleResolution res = lib.resolve(kind, a, b);
    int order = 0;
    for (const RuleSet& set : lib.sets) {
        for (const RuleVerdictRow& v : set.rules.verdicts(kind, a, b)) {
            if (v.verdict == RuleVerdict::OtherKind || !v.rule)
                continue;
            const DesignRule& rule = *v.rule;
            EffectiveRuleRow row;
            row.kind = kind;
            row.name = rule.name;
            row.set = set.name;
            row.setPriority = set.priority;
            row.rulePriority = rule.priority;
            row.rank = scopeRank(rule.scope1, rule.scope2);
            row.origin = viaNetClass(rule, a) ? RuleOrigin::NetClass : RuleOrigin::PcbRule;
            row.scope = rowScope(rule);
            row.value = rowValue(rule, kind);
            row.applied = set.applied;
            row.eligible = v.verdict == RuleVerdict::Match;
            row.originText =
                row.origin == RuleOrigin::NetClass
                    ? QStringLiteral("pcb rule '%1' in set '%2' — applies through net class '%3' "
                                     "(set priority %4, rule priority %5)")
                          .arg(rule.name, set.name, a.netClass)
                          .arg(set.priority)
                          .arg(rule.priority)
                    : QStringLiteral("pcb rule '%1' in set '%2' (set priority %3, rule priority %4)")
                          .arg(rule.name, set.name)
                          .arg(set.priority)
                          .arg(rule.priority);
            switch (v.verdict) {
            case RuleVerdict::Disabled:
                row.note = QStringLiteral("disabled");
                break;
            case RuleVerdict::Unsupported:
                row.note = QStringLiteral("scope not evaluated: %1").arg(v.unsupported);
                break;
            case RuleVerdict::NoMatch:
                row.note = QStringLiteral("scope does not claim this subject");
                break;
            case RuleVerdict::OtherKind:
            case RuleVerdict::Match:
                break;
            }
            if (!set.applied)
                row.note = row.note.isEmpty() ? QStringLiteral("set staged — not consulted")
                                              : row.note + QStringLiteral(" · set staged");
            row.order = order++;
            rows.push_back(std::move(row));
        }
    }

    // ---- the schematic's directives that claim this subject. The directive
    // model spells its kinds in lower case ("width") and its own selector is
    // case-sensitive (Constraints.h) — so the RULE kind is translated once, here,
    // and never re-spelled at a call site.
    const QString constraintKindName = constraintKind(kind);
    for (const SchConstraint* c :
         sch.forSubject(constraintKindName, a.net, a.netClass, a.component)) {
        EffectiveRuleRow row;
        row.kind = kind;
        row.name = c->label.isEmpty() ? QStringLiteral("directive") : c->label;
        row.origin = RuleOrigin::Schematic;
        row.rank = c->rank();
        row.originText = QStringLiteral("schematic directive on %1 (entity %2)")
                             .arg(c->origin())
                             .arg(c->entity);
        row.scope = c->origin();
        row.value = QStringLiteral("%1 mm").arg(c->mm, 0, 'f', 4);
        row.applied = true;
        row.eligible = true;
        row.directive = c->entity;
        row.mm = c->mm;
        row.order = order++;
        rows.push_back(std::move(row));
    }

    // ---- resolution order: the M5c ladder (most specific claim first), then the
    // rule's own priority, then the set priority, then file order. An ineligible
    // row is listed BELOW every eligible one: it never took part.
    std::stable_sort(rows.begin(), rows.end(), [](const EffectiveRuleRow& x,
                                                 const EffectiveRuleRow& y) {
        if (x.eligible != y.eligible)
            return x.eligible; // eligible first
        if (x.rank != y.rank)
            return x.rank > y.rank; // the more specific claim first
        if (x.origin != y.origin)
            return x.origin == RuleOrigin::Schematic; // a stated intent before an implementation
        if (x.rulePriority != y.rulePriority && x.origin != RuleOrigin::Schematic)
            return x.rulePriority < y.rulePriority; // 1 = highest
        if (x.setPriority != y.setPriority && x.origin != RuleOrigin::Schematic)
            return x.setPriority < y.setPriority;
        return x.order < y.order;
    });

    // ---- the winner, named by the kernel and by nobody else
    // A kind the constraint model does not know (PolygonConnect) has no schematic
    // side at all: the library's answer is the whole story, and no conflict is
    // invented between a rule and a directive that cannot exist.
    const EffectiveConstraint ec =
        constraintKindName.isEmpty()
            ? EffectiveConstraint{}
            : resolveConstraint(sch, lib, classes, constraintKindName, a);
    const bool schemaDecided = ec.found && (ec.winner == QLatin1String("schema")
                                            || (!ec.conflict && ec.origin == ConstraintOrigin::Schema));
    const bool pcbDecided = ec.found && (ec.winner == QLatin1String("pcb")
                                        || (!ec.conflict && ec.origin == ConstraintOrigin::PcbRule));
    for (EffectiveRuleRow& row : rows) {
        if (schemaDecided && row.origin == RuleOrigin::Schematic && row.directive == ec.directive) {
            row.winner = true;
        } else if (pcbDecided && row.origin != RuleOrigin::Schematic && row.name == ec.rule
                   && (ec.ruleSet.isEmpty() || row.set == ec.ruleSet)) {
            row.winner = true;
        } else if (!ec.found && !res.ruleName.isEmpty() && row.origin != RuleOrigin::Schematic
                   && row.name == res.ruleName && (res.ruleSet.isEmpty() || row.set == res.ruleSet)) {
            // No value is stated for this kind by either side, but the board's
            // rule is still the one that applies — name it, without a value.
            row.winner = true;
            row.note = row.note.isEmpty() ? QStringLiteral("states no value for this kind")
                                          : row.note;
        }
    }

    // ---- conflicts, carried as conflicts
    if (ec.conflict) {
        const QString reason = ec.reason;
        if (!ec.tied.isEmpty()) {
            // Two directives of the same specificity disagree: nobody wins.
            for (EffectiveRuleRow& row : rows)
                if (row.origin == RuleOrigin::Schematic) {
                    row.conflict = true;
                    row.winner = false;
                    row.note = reason;
                }
        } else {
            for (EffectiveRuleRow& row : rows) {
                if (row.origin == RuleOrigin::Schematic && row.directive == ec.directive) {
                    row.conflict = true;
                    row.note = reason;
                } else if (row.origin != RuleOrigin::Schematic && row.name == ec.rule
                           && (ec.ruleSet.isEmpty() || row.set == ec.ruleSet)) {
                    row.conflict = true;
                    row.note = reason;
                }
            }
        }
    }
    if (res.conflict) {
        // A tie inside the winning set, or two sets tied on both axes.
        for (EffectiveRuleRow& row : rows) {
            if (row.origin == RuleOrigin::Schematic)
                continue;
            const bool tied = res.tiedSets.isEmpty()
                                  ? res.tied.contains(row.name)
                                  : (res.tiedSets.contains(row.set) && res.tied.contains(row.name));
            if (!tied)
                continue;
            row.conflict = true;
            row.winner = false;
            row.note = res.tiedSets.isEmpty()
                           ? QStringLiteral("tied at rule priority %1 with %2: no winner chosen")
                                 .arg(res.priority)
                                 .arg(res.tied.join(QStringLiteral(", ")))
                           : QStringLiteral("tied on both axes (rule priority %1, set priority %2): "
                                            "sets %3")
                                 .arg(res.priority)
                                 .arg(res.setPriority)
                                 .arg(res.tiedSets.join(QStringLiteral(", ")));
        }
    }
    return rows;
}

std::vector<EffectiveRuleRow> effectiveRuleRows(const NetClassSet& classes, const RuleLibrary& lib,
                                                const SchConstraintSet& sch, const ScopeSubject& a,
                                                const ScopeSubject& b)
{
    std::vector<EffectiveRuleRow> out;
    for (const QString& kind : inspectorKinds(a.isPad)) {
        const std::vector<EffectiveRuleRow> part =
            effectiveRuleRows(classes, lib, sch, kind, a, b);
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

QString effectiveRowSummary(const std::vector<EffectiveRuleRow>& rows, const QString& kind)
{
    const EffectiveRuleRow* win = nullptr;
    QStringList conflicts;
    int eligible = 0;
    for (const EffectiveRuleRow& r : rows) {
        if (r.kind != kind)
            continue;
        if (r.eligible)
            ++eligible;
        if (r.winner && !win)
            win = &r;
        if (r.conflict && !conflicts.contains(r.originText))
            conflicts.append(r.originText);
    }
    if (win) {
        const QString from = win->origin == RuleOrigin::Schematic
                                 ? win->originText
                                 : QStringLiteral("rule '%1' of set '%2'").arg(win->name, win->set);
        QString line = QStringLiteral("%1: %2 wins").arg(kind, from);
        if (!win->value.isEmpty())
            line += QStringLiteral(" — %1").arg(win->value);
        if (!conflicts.isEmpty())
            line += QStringLiteral(" (conflict: %1)")
                        .arg(conflicts.join(QStringLiteral(" vs ")));
        return line;
    }
    if (!conflicts.isEmpty())
        return QStringLiteral("%1: CONFLICT — %2; nobody wins")
            .arg(kind, conflicts.join(QStringLiteral(" vs ")));
    if (eligible == 0)
        return QStringLiteral("%1: no rule applies").arg(kind);
    return QStringLiteral("%1: %2 rule(s) apply, none states a value").arg(kind).arg(eligible);
}

ScopeSubject RuleInspection::subjectFor(const NetClassSet& classes) const
{
    ScopeSubject a;
    a.net = net;
    a.component = component;
    a.layer = layer;
    a.isPad = isPad;
    if (!net.isEmpty()) {
        const NetClassResolution cr = classes.resolveNet(net);
        if (!cr.ambiguous)
            a.netClass = cr.className;
    }
    return a;
}

QString RuleInspection::describe(const NetClassSet& classes) const
{
    if (!active)
        return QStringLiteral("no subject — select an object on the board, or type "
                              "PCBRULE INSPECT NET <net>");
    QStringList parts;
    parts << (isPad ? QStringLiteral("pad %1.%2 (net '%3')").arg(component, pad, net)
                    : QStringLiteral("net '%1'").arg(net));
    if (!net.isEmpty()) {
        const NetClassResolution cr = classes.resolveNet(net);
        if (cr.ambiguous)
            parts << QStringLiteral("class AMBIGUOUS (%1)")
                         .arg(cr.candidates.join(QStringLiteral("/")));
        else if (!cr.className.isEmpty())
            parts << QStringLiteral("class '%1'%2")
                         .arg(cr.className,
                              cr.viaSuperClass ? QStringLiteral(" (built-in)") : QString());
    }
    if (layer > 0)
        parts << QStringLiteral("layer %1").arg(layer);
    return parts.join(QStringLiteral(" · "));
}

} // namespace pcb
} // namespace viki
