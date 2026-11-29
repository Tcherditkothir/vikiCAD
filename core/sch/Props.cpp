#include "sch/Props.h"

#include <algorithm>
#include <map>

#include "doc/Block.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "sch/Annotate.h"
#include "sch/Netlist.h"
#include "sch/SymbolLib.h"

namespace viki {
namespace sch {
namespace {

QString attr(const InsertEntity& ins, const char* key)
{
    return ins.attributes.value(QLatin1String(key)).toString();
}

void setAttr(InsertEntity& ins, const char* key, const QString& value)
{
    ins.attributes[QLatin1String(key)] = value;
}

int pinCount(const Document& doc, const InsertEntity& ins)
{
    const BlockDef* def = doc.blockByName(ins.blockName);
    return def ? int(readBlockPins(*def).size()) : 0;
}

// designator -> the first net it hangs on. A duplicated designator resolves to
// the first net found; the ambiguity is reported, never averaged away.
std::map<QString, QString> netByDesignator(const Netlist& nl)
{
    std::map<QString, QString> out;
    for (const NetEntry& net : nl.nets) {
        for (const NetPin& pin : net.pins) {
            if (pin.designator.isEmpty())
                continue;
            out.emplace(pin.designator, net.name);
        }
    }
    return out;
}

} // namespace

QString schFieldName(SchField f)
{
    switch (f) {
    case SchField::Value: return QStringLiteral("value");
    case SchField::Designator: return QStringLiteral("designator");
    case SchField::Footprint: return QStringLiteral("footprint");
    case SchField::Symbol: return QStringLiteral("symbol");
    }
    return QStringLiteral("value");
}

QString schFieldLabel(SchField f)
{
    switch (f) {
    case SchField::Value: return QStringLiteral("Valeur");
    case SchField::Designator: return QStringLiteral("Désignateur");
    case SchField::Footprint: return QStringLiteral("Empreinte");
    case SchField::Symbol: return QStringLiteral("Type");
    }
    return QStringLiteral("Valeur");
}

bool schFieldFromName(const QString& name, SchField* out)
{
    const QString n = name.trimmed().toLower();
    if (n == QLatin1String("value") || n == QLatin1String("valeur")) {
        *out = SchField::Value;
        return true;
    }
    if (n == QLatin1String("designator") || n == QLatin1String("designateur")
        || n == QLatin1String("ref") || n == QLatin1String("refdes")) {
        *out = SchField::Designator;
        return true;
    }
    if (n == QLatin1String("footprint") || n == QLatin1String("empreinte")) {
        *out = SchField::Footprint;
        return true;
    }
    if (n == QLatin1String("symbol") || n == QLatin1String("type")) {
        *out = SchField::Symbol;
        return true;
    }
    return false;
}

bool schFieldEditable(SchField f)
{
    return f != SchField::Symbol;
}

bool SchPropSet::homogeneous(SchField f, QString* common) const
{
    if (items.empty()) {
        if (common)
            common->clear();
        return false;
    }
    QString first;
    for (const ComponentProps& c : items) {
        QString v;
        switch (f) {
        case SchField::Value: v = c.value; break;
        case SchField::Designator: v = c.designator; break;
        case SchField::Footprint: v = c.footprint; break;
        case SchField::Symbol: v = c.symbol; break;
        }
        if (&c == &items.front())
            first = v;
        else if (v != first) {
            if (common)
                common->clear();
            return false;
        }
    }
    if (common)
        *common = first;
    return true;
}

SchPropSet readSchProps(const Document& doc, const std::vector<EntityId>& ids)
{
    SchPropSet set;
    for (const EntityId id : ids) {
        const Entity* e = doc.entity(id);
        if (!e || !isComponentInsert(doc, *e)) {
            ++set.skipped;
            continue;
        }
        const auto* ins = static_cast<const InsertEntity*>(e);
        ComponentProps c;
        c.id = id;
        c.symbol = ins->blockName;
        c.designator = attr(*ins, "DESIGNATOR");
        c.value = attr(*ins, "VALUE");
        c.footprint = attr(*ins, "FOOTPRINT");
        c.pins = pinCount(doc, *ins);
        set.items.push_back(std::move(c));
    }
    if (set.items.empty())
        return set;

    // ---- connectivity (S2), only when the sheet has something to connect
    const Netlist nl = buildNetlist(doc);
    const std::map<QString, QString> netOf = netByDesignator(nl);

    // ---- the design model (S6), read off the document
    pcb::NetClassSet classes;
    pcb::DesignRuleSet rules;
    if (doc.hasPcbDesign()) {
        pcb::pcbDesignFromJson(doc.pcbDesign(), classes, rules);
        set.hasDesign = true;
    }
    // An Altium rule carries SCOPE2EXPRESSION only when it has two scopes: a
    // Width rule has one. S6's resolve() treats an empty scope as UNSUPPORTED
    // (it refuses to guess), which would hide every single-scope rule from this
    // panel. Here the absence of a second scope means "All" — and only here.
    for (pcb::DesignRule& r : rules.rules) {
        if (r.scope2.trimmed().isEmpty())
            r.scope2 = QStringLiteral("All");
    }

    for (ComponentProps& c : set.items) {
        const auto it = netOf.find(c.designator);
        if (it != netOf.end())
            c.net = it->second;
        if (!set.hasDesign || c.net.isEmpty())
            continue;
        const pcb::NetClassResolution res = classes.resolveNet(c.net);
        if (res.ambiguous) {
            c.ruleNote = QStringLiteral("net \"%1\" claimed by %2 classes (%3)")
                             .arg(c.net, QString::number(res.candidates.size()),
                                  res.candidates.join(QLatin1Char(' ')));
            continue;
        }
        c.netClass = res.viaSuperClass ? QString() : res.className;

        pcb::ScopeSubject subject;
        subject.net = c.net;
        subject.netClass = c.netClass;
        subject.component = c.designator;
        // Width first (the rule a schematic edit most often has to respect),
        // then Clearance. The kind that WINS is named, with its scope conflict
        // if it has one.
        for (const char* kind : {"Width", "Clearance"}) {
            const pcb::RuleResolution rr = rules.resolve(QLatin1String(kind), subject);
            if (!rr.found)
                continue;
            c.ruleKind = QLatin1String(kind);
            c.ruleName = rr.ruleName;
            if (rr.conflict)
                c.ruleNote = QStringLiteral("%1 rules tie at priority %2 (%3)")
                                 .arg(QLatin1String(kind), QString::number(rr.priority),
                                      rr.tied.join(QLatin1String(", ")));
            break;
        }
    }
    return set;
}

SchPropEdit setSchProp(Document& doc, const std::vector<EntityId>& ids, SchField field,
                       const QString& value)
{
    SchPropEdit res;
    if (!schFieldEditable(field)) {
        res.error = QStringLiteral("%1 is read-only (it is the block the component "
                                   "inserts — change the symbol, not the field)")
                        .arg(schFieldName(field));
        return res;
    }

    // ---- what the selection holds
    std::vector<EntityId> comps;
    for (const EntityId id : ids) {
        const Entity* e = doc.entity(id);
        if (e && isComponentInsert(doc, *e))
            comps.push_back(id);
        else
            ++res.skipped;
    }
    res.components = int(comps.size());
    if (comps.empty()) {
        res.error = QStringLiteral("no component in the selection (%1 selected) — "
                                   "select a placed symbol")
                        .arg(ids.size());
        return res;
    }

    QString wanted = value;
    if (field == SchField::Designator) {
        wanted = value.trimmed().toUpper();
        if (wanted.isEmpty()) {
            res.error = QStringLiteral("a designator cannot be empty — use ANNOTATE");
            return res;
        }
        // No duplicate through the front door either: a designator is a key.
        for (const EntityId id : doc.drawOrder()) {
            if (std::find(comps.begin(), comps.end(), id) != comps.end())
                continue;
            const Entity* e = doc.entity(id);
            if (!e || !isComponentInsert(doc, *e))
                continue;
            const auto* ins = static_cast<const InsertEntity*>(e);
            if (attr(*ins, "DESIGNATOR").compare(wanted, Qt::CaseInsensitive) == 0) {
                res.error = QStringLiteral("designator %1 is already used by #%2 — "
                                           "ANNOTATE resolves duplicates")
                                .arg(wanted)
                                .arg(qlonglong(id));
                return res;
            }
        }
    }

    const char* key = field == SchField::Value       ? "VALUE"
                      : field == SchField::Designator ? "DESIGNATOR"
                                                      : "FOOTPRINT";

    // ---- how many actually change (and the common 'before')
    SchPropSet before = readSchProps(doc, comps);
    before.homogeneous(field, &res.before);
    std::vector<EntityId> todo;
    for (const ComponentProps& c : before.items) {
        const QString cur = field == SchField::Value        ? c.value
                            : field == SchField::Designator ? c.designator
                                                            : c.footprint;
        if (cur != wanted)
            todo.push_back(c.id);
    }
    res.after = wanted;
    if (todo.empty()) {
        res.ok = true;
        res.notes << QStringLiteral("%1: already \"%2\" on %3 component(s) — nothing "
                                    "to change")
                         .arg(schFieldName(field), wanted,
                              QString::number(res.components));
        return res;
    }

    {
        TransactionScope scope(doc, QStringLiteral("EDIT %1").arg(schFieldName(field).toUpper()));
        for (const EntityId id : todo) {
            if (InsertEntity* ins = dynamic_cast<InsertEntity*>(doc.beginModify(id))) {
                setAttr(*ins, key, wanted);
                doc.endModify(id);
            }
        }
        scope.commit();
    }
    res.changed = int(todo.size());
    res.ok = true;
    const QString skipped = res.skipped > 0
                                ? QStringLiteral(", %1 non-component(s) skipped")
                                      .arg(res.skipped)
                                : QString();
    res.notes << QStringLiteral("%1 -> \"%2\" on %3 component(s)%4 (one transaction)")
                     .arg(schFieldName(field), wanted, QString::number(res.changed),
                          skipped);
    return res;
}

} // namespace sch
} // namespace viki
