#include "RuleEdit.h"

#include <QCryptographicHash>
#include <QJsonDocument>

namespace viki {
namespace pcb {

namespace {

// The parameters a rule actually carries, for an error a human can act on.
QString paramList(const DesignRule& rule)
{
    QStringList names;
    for (const RuleParam& p : rule.params)
        names.append(p.name);
    return names.isEmpty() ? QStringLiteral("(none)") : names.join(QStringLiteral(", "));
}

QString setList(const RuleLibrary& lib)
{
    const QStringList names = lib.names();
    return names.isEmpty() ? QStringLiteral("(none)") : names.join(QStringLiteral(", "));
}

// A parameter name as spelled by the file; the match is case-insensitive because
// a human types "gap" and means "GAP", but the STORED spelling is never changed.
RuleParam* findParam(DesignRule& rule, const QString& name)
{
    for (RuleParam& p : rule.params)
        if (p.name.compare(name, Qt::CaseInsensitive) == 0)
            return &p;
    return nullptr;
}

} // namespace

bool setRuleParam(RuleLibrary& lib, const QString& setName, const QString& ruleName,
                  const QString& paramName, const QString& rawValue, QString* error,
                  QString* beforeRaw)
{
    if (beforeRaw)
        beforeRaw->clear();
    RuleSet* set = lib.byName(setName);
    if (!set) {
        if (error)
            *error = QStringLiteral("no rule set named '%1' — present: %2")
                         .arg(setName, setList(lib));
        return false;
    }
    DesignRule* rule = set->rules.byName(ruleName);
    if (!rule) {
        if (error)
            *error = QStringLiteral("no rule named '%1' in set '%2'").arg(ruleName, set->name);
        return false;
    }
    RuleParam* p = findParam(*rule, paramName);
    if (!p) {
        if (error)
            *error = QStringLiteral("rule '%1' (%2) carries no parameter '%3' — it has: %4")
                         .arg(rule->name, rule->kind, paramName, paramList(*rule));
        return false;
    }
    const QString raw = rawValue.trimmed();
    if (raw.isEmpty()) {
        if (error)
            *error = QStringLiteral("the value is empty");
        return false;
    }
    if (beforeRaw)
        *beforeRaw = p->raw;
    // Typed the way the file types it: a value carrying mil/mm/in stays a
    // length with millimetres computed; anything else keeps its raw text.
    const RuleParam typed = makeRuleParam(p->name, raw);
    *p = typed;
    return true;
}

bool setRuleEnabled(RuleLibrary& lib, const QString& setName, const QString& ruleName,
                    bool enabled, QString* error)
{
    RuleSet* set = lib.byName(setName);
    if (!set) {
        if (error)
            *error = QStringLiteral("no rule set named '%1' — present: %2")
                         .arg(setName, setList(lib));
        return false;
    }
    DesignRule* rule = set->rules.byName(ruleName);
    if (!rule) {
        if (error)
            *error = QStringLiteral("no rule named '%1' in set '%2'").arg(ruleName, set->name);
        return false;
    }
    rule->enabled = enabled;
    return true;
}

bool setSetPriority(RuleLibrary& lib, const QString& setName, int priority, QString* error)
{
    RuleSet* set = lib.byName(setName);
    if (!set) {
        if (error)
            *error = QStringLiteral("no rule set named '%1' — present: %2")
                         .arg(setName, setList(lib));
        return false;
    }
    if (priority < 1) {
        if (error)
            *error = QStringLiteral("priority %1 is not >= 1 (1 = highest)").arg(priority);
        return false;
    }
    set->priority = priority;
    return true;
}

bool setSetApplied(RuleLibrary& lib, const QString& setName, bool applied, QString* error)
{
    RuleSet* set = lib.byName(setName);
    if (!set) {
        if (error)
            *error = QStringLiteral("no rule set named '%1' — present: %2")
                         .arg(setName, setList(lib));
        return false;
    }
    set->applied = applied;
    return true;
}

bool addClassMember(NetClassSet& classes, const QString& className, const QString& member,
                    QString* error)
{
    NetClass* c = classes.byName(className);
    if (!c) {
        if (error)
            *error = QStringLiteral("no class named '%1'").arg(className);
        return false;
    }
    const QString m = member.trimmed();
    if (m.isEmpty()) {
        if (error)
            *error = QStringLiteral("the member name is empty");
        return false;
    }
    if (c->members.contains(m)) {
        if (error)
            *error = QStringLiteral("'%1' is already a member of '%2'").arg(m, c->name);
        return false;
    }
    c->members.append(m);
    return true;
}

bool removeClassMember(NetClassSet& classes, const QString& className, const QString& member,
                       QString* error)
{
    NetClass* c = classes.byName(className);
    if (!c) {
        if (error)
            *error = QStringLiteral("no class named '%1'").arg(className);
        return false;
    }
    const int before = c->members.size();
    c->members.removeAll(member);
    if (c->members.size() == before) {
        if (error)
            *error = QStringLiteral("'%1' is not a member of '%2'").arg(member, c->name);
        return false;
    }
    return true;
}

QString designHash(const NetClassSet& classes, const RuleLibrary& lib,
                   const ClearanceMatrix& matrix)
{
    return designHash(pcbDesignToJson(classes, lib, matrix));
}

QString designHash(const QJsonObject& design)
{
    return QString::fromLatin1(QCryptographicHash::hash(
                                   QJsonDocument(design).toJson(QJsonDocument::Compact),
                                   QCryptographicHash::Sha256)
                                   .toHex());
}

} // namespace pcb
} // namespace viki
