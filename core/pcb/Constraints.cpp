#include "pcb/Constraints.h"

#include <algorithm>
#include <cmath>

#include "doc/Annotations.h"

// See pcb/Constraints.h for the model, the transport and the resolution ladder.
namespace viki {
namespace pcb {

const char* const kConstraintTag = "sch.constraint";
const char* const kConstraintTargetTag = "sch.constraint.target";
const char* const kConstraintNameTag = "sch.constraint.name";
const char* const kConstraintMmTag = "sch.constraint.mm";

namespace {

constexpr double kEps = 1e-9;

} // namespace

// Altium's rule scope language, reduced to the one question the ladder needs:
// HOW WIDE is this rule's claim? 3 = one net, 2 = a net class, 1 = a component,
// 0 = the whole board (SCOPE = All). Anything the model cannot read counts as
// board-wide, which is the conservative side: it never outranks a directive.
// Public since E4: the rules inspector (pcb/EffectiveRules.h) shows the same
// rank, and a second copy of this ladder would be a second opinion.
int scopeRank(const QString& a, const QString& b)
{
    const auto rank = [](const QString& e) {
        const QString s = e.toLower();
        if (s.contains(QLatin1String("innet(")))
            return 3;
        if (s.contains(QLatin1String("innetclass(")))
            return 2;
        if (s.contains(QLatin1String("incomponent(")))
            return 1;
        return 0;
    };
    return std::max(rank(a), rank(b));
}

namespace {

const DesignRule* findRule(const RuleLibrary& lib, const QString& setName, const QString& ruleName)
{
    if (!setName.isEmpty()) {
        const RuleSet* set = lib.byName(setName);
        return set ? set->rules.byName(ruleName) : nullptr;
    }
    // No set named: the caller resolved through the flat S6 overload.
    for (const RuleSet& set : lib.sets) {
        if (const DesignRule* r = set.rules.byName(ruleName))
            return r;
    }
    return nullptr;
}

QString ruleOrigin(const EffectiveConstraint& ec)
{
    if (ec.rule.isEmpty())
        return QStringLiteral("no pcb rule answers");
    return ec.ruleSet.isEmpty()
               ? QStringLiteral("pcb rule '%1'").arg(ec.rule)
               : QStringLiteral("pcb rule '%1' in set '%2'").arg(ec.rule, ec.ruleSet);
}

} // namespace

QString constraintKind(const QString& word)
{
    const QString w = word.trimmed().toLower();
    if (w == QLatin1String("width") || w == QLatin1String("clearance"))
        return w;
    return QString();
}

QString constraintRuleKind(const QString& kind)
{
    if (kind == QLatin1String("width"))
        return QStringLiteral("Width");
    if (kind == QLatin1String("clearance"))
        return QStringLiteral("Clearance");
    return QString();
}

QString constraintRuleParam(const QString& kind)
{
    if (kind == QLatin1String("width"))
        return QStringLiteral("MINLIMIT");
    if (kind == QLatin1String("clearance"))
        return QStringLiteral("GAP");
    return QString();
}

// ------------------------------------------------------------- SchConstraint

int SchConstraint::rank() const
{
    if (targetKind == QLatin1String("net"))
        return 3;
    if (targetKind == QLatin1String("class"))
        return 2;
    if (targetKind == QLatin1String("component"))
        return 1;
    return 0;
}

QString SchConstraint::origin() const
{
    return QStringLiteral("%1 %2").arg(targetKind, target);
}

QString SchConstraint::text() const
{
    return QStringLiteral("%1 >= %2 mm on %3 (entity %4)")
        .arg(kind)
        .arg(mm, 0, 'f', 4)
        .arg(origin())
        .arg(entity);
}

int SchConstraintSet::countOf(const QString& kind) const
{
    int n = 0;
    for (const SchConstraint& c : items)
        if (c.kind == kind)
            n += 1;
    return n;
}

QStringList SchConstraintSet::kinds() const
{
    QStringList out;
    for (const SchConstraint& c : items)
        if (!out.contains(c.kind))
            out << c.kind;
    return out;
}

std::vector<const SchConstraint*> SchConstraintSet::forSubject(const QString& kind,
                                                               const QString& net,
                                                               const QString& netClass,
                                                               const QString& component) const
{
    std::vector<const SchConstraint*> out;
    for (const SchConstraint& c : items) {
        if (c.kind != kind)
            continue;
        bool hits = false;
        if (c.targetKind == QLatin1String("net"))
            hits = !net.isEmpty() && c.target == net;
        else if (c.targetKind == QLatin1String("class"))
            hits = !netClass.isEmpty() && c.target == netClass;
        else if (c.targetKind == QLatin1String("component"))
            hits = !component.isEmpty() && c.target == component;
        if (hits)
            out.push_back(&c);
    }
    // Most specific first; ties keep placement order (a stable sort, so the
    // report is reproducible and the tie-breaker is never the alphabet).
    std::stable_sort(out.begin(), out.end(),
                     [](const SchConstraint* a, const SchConstraint* b) {
                         return a->rank() > b->rank();
                     });
    return out;
}

SchConstraintSet harvestSchConstraints(const Document& doc)
{
    SchConstraintSet set;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString kind = constraintKind(x.value(QLatin1String(kConstraintTag)).toString());
        if (kind.isEmpty())
            continue;
        SchConstraint c;
        c.kind = kind;
        c.targetKind = x.value(QLatin1String(kConstraintTargetTag)).toString().trimmed().toLower();
        // A tag bag written by hand (a script, a test fixture) may omit the
        // target kind: a net is the Altium default for a directive on a wire.
        if (c.targetKind.isEmpty())
            c.targetKind = QStringLiteral("net");
        c.target = x.value(QLatin1String(kConstraintNameTag)).toString();
        c.mm = x.value(QLatin1String(kConstraintMmTag)).toDouble();
        c.entity = id;
        if (const auto* t = dynamic_cast<const TextEntity*>(e))
            c.label = t->text();
        set.items.push_back(std::move(c));
    }
    return set;
}

QString constraintsToText(const SchConstraintSet& set, const QString& source)
{
    QStringList out;
    out << QStringLiteral("Constraint directives of %1: %2").arg(source).arg(set.size());
    if (set.empty()) {
        out << QStringLiteral("  none — the project states no constraint on the schematic side");
        return out.join(QLatin1Char('\n'));
    }
    const QStringList kinds = set.kinds();
    for (const QString& k : kinds) {
        out << QStringLiteral("  %1  %2 directive(s)").arg(k).arg(set.countOf(k));
        for (const SchConstraint& c : set.items) {
            if (c.kind != k)
                continue;
            out << QStringLiteral("    %1").arg(c.text());
            if (!c.label.isEmpty())
                out << QStringLiteral("      reads: \"%1\"").arg(c.label);
        }
    }
    return out.join(QLatin1Char('\n'));
}

// -------------------------------------------------------- resolveConstraint

EffectiveConstraint resolveConstraint(const SchConstraintSet& sch, const RuleLibrary& rules,
                                       const NetClassSet& classes, const QString& kind,
                                       const ScopeSubject& subject)
{
    (void)classes; // the subject already carries its resolved class
    EffectiveConstraint ec;
    ec.kind = kind;

    // ---- schematic side: the most specific directive(s) that claim the subject
    const std::vector<const SchConstraint*> cands =
        sch.forSubject(kind, subject.net, subject.netClass, subject.component);
    const SchConstraint* schPick = nullptr;
    std::vector<const SchConstraint*> top;
    if (!cands.empty()) {
        const int best = cands.front()->rank();
        for (const SchConstraint* c : cands)
            if (c->rank() == best)
                top.push_back(c);
        schPick = top.front();
        ec.schemaRank = best;
        ec.directive = schPick->entity;
        // Two directives at the SAME specificity that disagree: a tie, named,
        // and neither is applied — the file order decides nothing.
        for (const SchConstraint* c : top) {
            if (std::fabs(c->mm - schPick->mm) > kEps) {
                ec.tied.clear();
                for (const SchConstraint* t : top) {
                    ec.tied << QStringLiteral("%1 (entity %2)").arg(t->mm, 0, 'f', 4).arg(t->entity);
                }
                break;
            }
        }
    }

    // ---- board side: the rule the library resolves for this subject
    const QString ruleKind = constraintRuleKind(kind);
    const QString ruleParam = constraintRuleParam(kind);
    RuleResolution res;
    const DesignRule* rule = nullptr;
    if (!ruleKind.isEmpty()) {
        res = rules.resolve(ruleKind, subject);
        if (res.found)
            rule = findRule(rules, res.ruleSet, res.ruleName);
    }
    const double ruleMm = rule ? rule->mm(ruleParam, -1.0) : -1.0;
    const bool ruleAnswers = rule && ruleMm > 0.0;
    if (rule) {
        ec.rule = rule->name;
        ec.ruleSet = res.ruleSet;
        ec.pcbRank = scopeRank(rule->scope1, rule->scope2);
    }

    const QString schemaOrigin =
        schPick ? QStringLiteral("schematic directive on %1 (entity %2)")
                      .arg(schPick->origin())
                      .arg(schPick->entity)
                : QString();

    // ---- a tie on the schematic side: nobody wins, and the reason says why
    if (!ec.tied.isEmpty()) {
        ec.conflict = true;
        ec.winner.clear();
        ec.reason = QStringLiteral("two schematic directives of the same specificity "
                                   "state different values (%1): neither is applied")
                        .arg(ec.tied.join(QStringLiteral(" vs ")));
        if (ruleAnswers) {
            ec.found = true;
            ec.mm = ruleMm;
            ec.origin = ConstraintOrigin::PcbRule;
            ec.originText = ruleOrigin(ec);
            ec.otherMm = schPick->mm;
            ec.otherOrigin = schemaOrigin;
            ec.reason += QStringLiteral("; the board's %1 applies").arg(ruleOrigin(ec));
        } else {
            ec.otherMm = schPick->mm;
            ec.otherOrigin = schemaOrigin;
            ec.reason += QStringLiteral("; no board rule answers either, so nothing applies");
        }
        return ec;
    }

    // ---- schematic only
    if (schPick && !ruleAnswers) {
        ec.found = true;
        ec.mm = schPick->mm;
        ec.origin = ConstraintOrigin::Schema;
        ec.originText = schemaOrigin;
        if (rule && !ec.rule.isEmpty())
            ec.otherOrigin = ruleOrigin(ec); // a rule that states no value is named, not a loser
        return ec;
    }

    // ---- board only (S6 / M5a behaviour, unchanged)
    if (!schPick) {
        ec.found = ruleAnswers;
        ec.mm = ruleAnswers ? ruleMm : 0.0;
        if (ruleAnswers) {
            ec.origin = ConstraintOrigin::PcbRule;
            ec.originText = ruleOrigin(ec);
        }
        return ec;
    }

    // ---- both sides answer
    ec.found = true;
    if (std::fabs(schPick->mm - ruleMm) <= kEps) {
        ec.mm = schPick->mm;
        ec.origin = ConstraintOrigin::Schema;
        ec.originText = schemaOrigin;
        ec.otherMm = ruleMm;
        ec.otherOrigin = ruleOrigin(ec);
        ec.reason = QStringLiteral("the schematic directive and the pcb rule state the same "
                                   "value — agreement, not a merge");
        return ec;
    }

    ec.conflict = true;
    if (ec.schemaRank > ec.pcbRank) {
        ec.winner = QStringLiteral("schema");
        ec.mm = schPick->mm;
        ec.origin = ConstraintOrigin::Schema;
        ec.originText = schemaOrigin;
        ec.otherMm = ruleMm;
        ec.otherOrigin = ruleOrigin(ec);
        ec.reason = QStringLiteral("the schematic directive is more specific (%1) than the "
                                   "board rule (%2)")
                        .arg(schPick->origin(), ec.pcbRank == 0
                                                    ? QStringLiteral("board-wide")
                                                    : QStringLiteral("rank %1").arg(ec.pcbRank));
    } else if (ec.pcbRank > ec.schemaRank) {
        ec.winner = QStringLiteral("pcb");
        ec.mm = ruleMm;
        ec.origin = ConstraintOrigin::PcbRule;
        ec.originText = ruleOrigin(ec);
        ec.otherMm = schPick->mm;
        ec.otherOrigin = schemaOrigin;
        ec.reason = QStringLiteral("the board rule is more specific (rank %1) than the "
                                   "schematic directive on %2 (rank %3)")
                        .arg(ec.pcbRank)
                        .arg(schPick->origin())
                        .arg(ec.schemaRank);
    } else {
        ec.winner = QStringLiteral("schema");
        ec.mm = schPick->mm;
        ec.origin = ConstraintOrigin::Schema;
        ec.originText = schemaOrigin;
        ec.otherMm = ruleMm;
        ec.otherOrigin = ruleOrigin(ec);
        ec.reason = QStringLiteral("equal specificity (rank %1): the project's stated intent "
                                   "on the schematic outranks the board's implementation")
                        .arg(ec.schemaRank);
    }
    return ec;
}

QStringList effectiveToText(const EffectiveConstraint& ec, const QString& indent)
{
    QStringList out;
    const QString label = ec.kind.isEmpty() ? QStringLiteral("constraint") : ec.kind;
    if (!ec.found) {
        out << QStringLiteral("%1%2  no value: %3").arg(indent, label, ec.originText.isEmpty()
                                                                  ? QStringLiteral("nothing states one")
                                                                  : ec.originText);
        if (!ec.tied.isEmpty())
            out << QStringLiteral("%1  conflict: %2").arg(indent, ec.reason);
        return out;
    }
    out << QStringLiteral("%1%2  %3 mm  from %4")
               .arg(indent, label)
               .arg(ec.mm, 0, 'f', 4)
               .arg(ec.originText);
    if (ec.conflict) {
        out << QStringLiteral("%1  conflict: %2 = %3 mm   vs   %4 = %5 mm")
                   .arg(indent)
                   .arg(ec.origin == ConstraintOrigin::Schema ? ec.originText : ec.otherOrigin)
                   .arg(ec.origin == ConstraintOrigin::Schema ? ec.mm : ec.otherMm, 0, 'f', 4)
                   .arg(ec.origin == ConstraintOrigin::Schema ? ec.otherOrigin : ec.originText)
                   .arg(ec.origin == ConstraintOrigin::Schema ? ec.otherMm : ec.mm, 0, 'f', 4);
        out << QStringLiteral("%1  winner: %2 — %3")
                   .arg(indent,
                        ec.winner.isEmpty() ? QStringLiteral("nobody") : ec.winner,
                        ec.reason);
    }
    return out;
}

} // namespace pcb
} // namespace viki
