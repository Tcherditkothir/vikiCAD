#include "DesignRules.h"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <cmath>

namespace viki {
namespace pcb {
namespace {

constexpr double kMilMm = 0.0254;

// Common record keys: everything else in the payload is a rule parameter.
bool isCommonKey(const QString& k)
{
    static const QStringList common{
        QStringLiteral("SELECTION"),   QStringLiteral("LAYER"),
        QStringLiteral("LOCKED"),      QStringLiteral("POLYGONOUTLINE"),
        QStringLiteral("USERROUTED"),  QStringLiteral("KEEPOUT"),
        QStringLiteral("UNIONINDEX"),  QStringLiteral("SELECTED"),
        QStringLiteral("RULEKIND"),    QStringLiteral("NETSCOPE"),
        QStringLiteral("LAYERKIND"),   QStringLiteral("SCOPE1EXPRESSION"),
        QStringLiteral("SCOPE2EXPRESSION"), QStringLiteral("NAME"),
        QStringLiteral("ENABLED"),     QStringLiteral("PRIORITY"),
        QStringLiteral("COMMENT"),     QStringLiteral("UNIQUEID"),
        QStringLiteral("DEFINEDBYLOGICALDOCUMENT"),
    };
    return common.contains(k);
}

// A length is a value that carries a unit. Bare numbers stay raw text: Altium
// writes counts, enums and ratios the same way, and guessing would invent
// millimetres that the file never stated.
bool lengthMm(const QString& raw, double& mm)
{
    QString s = raw.trimmed();
    double scale = 0.0;
    if (s.endsWith(QLatin1String("mil"), Qt::CaseInsensitive)) {
        scale = kMilMm;
        s.chop(3);
    } else if (s.endsWith(QLatin1String("mm"), Qt::CaseInsensitive)) {
        scale = 1.0;
        s.chop(2);
    } else if (s.endsWith(QLatin1String("in"), Qt::CaseInsensitive)) {
        scale = 25.4;
        s.chop(2);
    }
    if (scale == 0.0)
        return false;
    bool ok = false;
    const double v = s.trimmed().toDouble(&ok);
    if (!ok)
        return false;
    mm = v * scale;
    return true;
}

// "InNet('A','B')" -> function "InNet", args {"A","B"}.
bool parseCall(const QString& expr, QString& function, QStringList& args)
{
    const int open = int(expr.indexOf(QLatin1Char('(')));
    if (open <= 0 || !expr.endsWith(QLatin1Char(')')))
        return false;
    function = expr.left(open).trimmed();
    if (function.isEmpty())
        return false;
    const QString inner = expr.mid(open + 1, expr.size() - open - 2);
    args.clear();
    QString current;
    bool inQuote = false;
    for (const QChar ch : inner) {
        if (ch == QLatin1Char('\'')) {
            inQuote = !inQuote;
            continue;
        }
        if (ch == QLatin1Char(',') && !inQuote) {
            args.append(current.trimmed());
            current.clear();
            continue;
        }
        current.append(ch);
    }
    const QString last = current.trimmed();
    if (!last.isEmpty() || !args.isEmpty())
        args.append(last);
    return !args.isEmpty();
}

bool anyOf(const QStringList& args, const QString& value)
{
    return !value.isEmpty() && args.contains(value);
}

} // namespace

// ------------------------------------------------------------ DesignRule

RuleParam makeRuleParam(const QString& name, const QString& raw)
{
    RuleParam p;
    p.name = name;
    p.raw = raw;
    p.isLength = lengthMm(raw, p.mm);
    return p;
}

bool isDesignRuleCommonKey(const QString& key) { return isCommonKey(key); }

const RuleParam* DesignRule::param(const QString& key) const
{
    for (const RuleParam& p : params)
        if (p.name == key)
            return &p;
    return nullptr;
}

QString DesignRule::raw(const QString& key) const
{
    const RuleParam* p = param(key);
    return p ? p->raw : QString();
}

double DesignRule::mm(const QString& key, double fallback) const
{
    const RuleParam* p = param(key);
    return p && p->isLength ? p->mm : fallback;
}

bool DesignRule::flag(const QString& key, bool fallback) const
{
    const QString v = raw(key).trimmed().toUpper();
    if (v == QLatin1String("TRUE"))
        return true;
    if (v == QLatin1String("FALSE"))
        return false;
    return fallback;
}

int DesignRule::integer(const QString& key, int fallback) const
{
    bool ok = false;
    const int v = raw(key).trimmed().toInt(&ok);
    return ok ? v : fallback;
}

// ------------------------------------------------------------------ scope

ScopeMatch evaluateScope(const QString& expression, const ScopeSubject& s)
{
    ScopeMatch r;
    const QString expr = expression.trimmed();
    if (expr.isEmpty()) {
        r.function = QStringLiteral("(empty)");
        return r;
    }

    if (expr.compare(QLatin1String("All"), Qt::CaseInsensitive) == 0) {
        r.supported = true;
        r.match = true;
        r.function = QStringLiteral("All");
        return r;
    }

    QString function;
    QStringList args;
    if (!parseCall(expr, function, args)) {
        // Bare predicates: IsPad, IsVia, ... — and everything else is named.
        r.function = expr;
        if (expr.compare(QLatin1String("IsPad"), Qt::CaseInsensitive) == 0) {
            r.supported = true;
            r.match = s.isPad;
        } else if (expr.compare(QLatin1String("IsVia"), Qt::CaseInsensitive) == 0) {
            r.supported = true;
            r.match = s.isVia;
        } else if (expr.compare(QLatin1String("IsTrack"), Qt::CaseInsensitive) == 0) {
            r.supported = true;
            r.match = s.isTrack;
        } else if (expr.compare(QLatin1String("IsFill"), Qt::CaseInsensitive) == 0) {
            r.supported = true;
            r.match = s.isFill;
        } else if (expr.compare(QLatin1String("IsRegion"), Qt::CaseInsensitive) == 0) {
            r.supported = true;
            r.match = s.isRegion;
        } else if (expr.compare(QLatin1String("IsComponent"), Qt::CaseInsensitive) == 0) {
            r.supported = true;
            r.match = s.isComponent;
        }
        return r;
    }

    r.function = function;
    if (function.compare(QLatin1String("InNet"), Qt::CaseInsensitive) == 0) {
        r.supported = true;
        r.match = anyOf(args, s.net);
    } else if (function.compare(QLatin1String("InNetClass"), Qt::CaseInsensitive) == 0) {
        r.supported = true;
        r.match = anyOf(args, s.netClass);
    } else if (function.compare(QLatin1String("InComponent"), Qt::CaseInsensitive) == 0) {
        r.supported = true;
        r.match = anyOf(args, s.component);
    } else if (function.compare(QLatin1String("InComponentClass"), Qt::CaseInsensitive) == 0) {
        r.supported = true;
        r.match = anyOf(args, s.componentClass);
    }
    // OnLayer, IsBGA, IsSOIC, IsLCC, (CompPinCount < 5) ... stay unsupported:
    // the function name is returned so the caller can name what was skipped.
    return r;
}

// -------------------------------------------------------------------- set

int DesignRuleSet::countOf(const QString& kind) const
{
    return int(std::count_if(rules.begin(), rules.end(),
                             [&kind](const DesignRule& r) { return r.kind == kind; }));
}

QStringList DesignRuleSet::kinds() const
{
    QStringList out;
    for (const DesignRule& r : rules)
        if (!out.contains(r.kind))
            out.append(r.kind);
    return out;
}

const DesignRule* DesignRuleSet::byName(const QString& name) const
{
    for (const DesignRule& r : rules)
        if (r.name == name)
            return &r;
    return nullptr;
}

DesignRule* DesignRuleSet::byName(const QString& name)
{
    for (DesignRule& r : rules)
        if (r.name == name)
            return &r;
    return nullptr;
}

QString ruleVerdictName(RuleVerdict v)
{
    switch (v) {
    case RuleVerdict::Match:
        return QStringLiteral("match");
    case RuleVerdict::NoMatch:
        return QStringLiteral("no-match");
    case RuleVerdict::Unsupported:
        return QStringLiteral("unsupported");
    case RuleVerdict::Disabled:
        return QStringLiteral("disabled");
    case RuleVerdict::OtherKind:
        return QStringLiteral("other-kind");
    }
    return QStringLiteral("other-kind");
}

std::vector<RuleVerdictRow> DesignRuleSet::verdicts(const QString& kind, const ScopeSubject& a,
                                                    const ScopeSubject& b) const
{
    std::vector<RuleVerdictRow> out;
    out.reserve(rules.size());
    for (const DesignRule& r : rules) {
        RuleVerdictRow row;
        row.rule = &r;
        if (r.kind.compare(kind, Qt::CaseInsensitive) != 0) {
            row.verdict = RuleVerdict::OtherKind;
            out.push_back(std::move(row));
            continue;
        }
        if (!r.enabled) {
            row.verdict = RuleVerdict::Disabled;
            out.push_back(std::move(row));
            continue;
        }
        // The SAME evaluator resolve() uses: one scope subset, one answer.
        const ScopeMatch s1 = evaluateScope(r.scope1, a);
        const ScopeMatch s2 = evaluateScope(r.scope2, b);
        if (!s1.supported || !s2.supported) {
            row.verdict = RuleVerdict::Unsupported;
            row.unsupported = !s1.supported ? r.scope1 : r.scope2;
        } else if (!s1.match || !s2.match) {
            row.verdict = RuleVerdict::NoMatch;
        } else {
            row.verdict = RuleVerdict::Match;
        }
        out.push_back(std::move(row));
    }
    return out;
}

RuleResolution DesignRuleSet::resolve(const QString& kind, const ScopeSubject& a,
                                      const ScopeSubject& b) const
{
    RuleResolution res;
    struct Candidate {
        const DesignRule* rule;
        int fileOrder;
    };
    std::vector<Candidate> candidates;

    for (int i = 0; i < int(rules.size()); ++i) {
        const DesignRule& r = rules.at(size_t(i));
        if (r.kind.compare(kind, Qt::CaseInsensitive) != 0)
            continue;
        if (!r.enabled) {
            res.disabled += 1;
            continue;
        }
        const ScopeMatch s1 = evaluateScope(r.scope1, a);
        const ScopeMatch s2 = evaluateScope(r.scope2, b);
        if (!s1.supported || !s2.supported) {
            const QString unsupported = !s1.supported ? r.scope1 : r.scope2;
            res.excluded.append(QStringLiteral("%1 [%2]").arg(r.name, unsupported));
            continue;
        }
        if (!s1.match || !s2.match)
            continue;
        candidates.push_back({&r, i});
    }

    // PRIORITY 1 is the highest, and file order breaks nothing: ties are not
    // resolved by position, they are REPORTED.
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& x, const Candidate& y) {
                         return x.rule->priority < y.rule->priority;
                     });
    for (const Candidate& c : candidates)
        res.candidates.append(c.rule->name);
    if (candidates.empty())
        return res;

    res.found = true;
    res.ruleName = candidates.front().rule->name;
    res.priority = candidates.front().rule->priority;
    for (const Candidate& c : candidates) {
        if (c.rule->priority != res.priority)
            break;
        res.tied.append(c.rule->name);
    }
    res.conflict = res.tied.size() > 1;
    return res;
}

QStringList DesignRuleSet::kindCounts() const
{
    QStringList out;
    for (const QString& k : kinds())
        out.append(QStringLiteral("%1 %2").arg(k).arg(countOf(k)));
    return out;
}

// ------------------------------------------------------------------- json

QJsonObject designRulesToJson(const DesignRuleSet& set)
{
    QJsonArray rules;
    for (const DesignRule& r : set.rules) {
        QJsonObject o;
        o.insert(QStringLiteral("tag"), r.recordTag);
        o.insert(QStringLiteral("kind"), r.kind);
        o.insert(QStringLiteral("name"), r.name);
        o.insert(QStringLiteral("enabled"), r.enabled);
        o.insert(QStringLiteral("priority"), r.priority);
        o.insert(QStringLiteral("netScope"), r.netScope);
        o.insert(QStringLiteral("scope1"), r.scope1);
        o.insert(QStringLiteral("scope2"), r.scope2);
        o.insert(QStringLiteral("layerKind"), r.layerKind);
        o.insert(QStringLiteral("layer"), r.layerName);
        o.insert(QStringLiteral("uniqueId"), r.uniqueId);
        o.insert(QStringLiteral("comment"), r.comment);
        QJsonArray params;
        for (const RuleParam& p : r.params) {
            QJsonObject po;
            po.insert(QStringLiteral("name"), p.name);
            po.insert(QStringLiteral("raw"), p.raw);
            params.append(po);
        }
        o.insert(QStringLiteral("params"), params);
        rules.append(o);
    }
    QJsonObject out;
    out.insert(QStringLiteral("rules"), rules);
    return out;
}

DesignRuleSet designRulesFromJson(const QJsonObject& obj)
{
    DesignRuleSet set;
    for (const QJsonValue& v : obj.value(QStringLiteral("rules")).toArray()) {
        const QJsonObject o = v.toObject();
        DesignRule r;
        r.recordTag = o.value(QStringLiteral("tag")).toInt(0);
        r.kind = o.value(QStringLiteral("kind")).toString();
        r.name = o.value(QStringLiteral("name")).toString();
        r.enabled = o.value(QStringLiteral("enabled")).toBool(true);
        r.priority = o.value(QStringLiteral("priority")).toInt(1);
        r.netScope = o.value(QStringLiteral("netScope")).toString();
        r.scope1 = o.value(QStringLiteral("scope1")).toString();
        r.scope2 = o.value(QStringLiteral("scope2")).toString();
        r.layerKind = o.value(QStringLiteral("layerKind")).toString();
        r.layerName = o.value(QStringLiteral("layer")).toString();
        r.uniqueId = o.value(QStringLiteral("uniqueId")).toString();
        r.comment = o.value(QStringLiteral("comment")).toString();
        for (const QJsonValue& pv : o.value(QStringLiteral("params")).toArray()) {
            const QJsonObject po = pv.toObject();
            RuleParam p;
            p.name = po.value(QStringLiteral("name")).toString();
            p.raw = po.value(QStringLiteral("raw")).toString();
            p.isLength = lengthMm(p.raw, p.mm);
            r.params.push_back(std::move(p));
        }
        set.rules.push_back(std::move(r));
    }
    return set;
}

QJsonObject pcbDesignToJson(const NetClassSet& classes, const DesignRuleSet& rules)
{
    QJsonObject out;
    out.insert(QStringLiteral("version"), 1);
    out.insert(QStringLiteral("classes"), netClassesToJson(classes).value(QStringLiteral("classes")));
    out.insert(QStringLiteral("rules"), designRulesToJson(rules).value(QStringLiteral("rules")));
    return out;
}

void pcbDesignFromJson(const QJsonObject& obj, NetClassSet& classes, DesignRuleSet& rules)
{
    QJsonObject c;
    c.insert(QStringLiteral("classes"), QJsonValue(obj.value(QStringLiteral("classes"))));
    classes = netClassesFromJson(c);
    QJsonObject r;
    r.insert(QStringLiteral("rules"), QJsonValue(obj.value(QStringLiteral("rules"))));
    rules = designRulesFromJson(r);
}

} // namespace pcb
} // namespace viki
