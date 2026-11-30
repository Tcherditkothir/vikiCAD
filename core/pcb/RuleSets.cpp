#include "RuleSets.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <algorithm>
#include <climits>

namespace viki {
namespace pcb {

const char* const kAltiumImportSetName = "altium-import";

namespace {

QString sha256Hex(const QJsonObject& obj)
{
    return QString::fromLatin1(
        QCryptographicHash::hash(QJsonDocument(obj).toJson(QJsonDocument::Compact),
                                 QCryptographicHash::Sha256)
            .toHex());
}

// Set names are printed in reports and in errors: a name that is only blanks
// would produce lines that look like a formatting bug.
QString trimmedName(const QString& name) { return name.trimmed(); }

} // namespace

// ------------------------------------------------------------------ library

int RuleLibrary::appliedCount() const
{
    return int(std::count_if(sets.begin(), sets.end(),
                             [](const RuleSet& s) { return s.applied; }));
}

int RuleLibrary::ruleCount(bool appliedOnly) const
{
    int n = 0;
    for (const RuleSet& s : sets)
        if (!appliedOnly || s.applied)
            n += s.rules.size();
    return n;
}

const RuleSet* RuleLibrary::byName(const QString& name) const
{
    const QString key = trimmedName(name);
    for (const RuleSet& s : sets)
        if (s.name == key)
            return &s;
    return nullptr;
}

RuleSet* RuleLibrary::byName(const QString& name)
{
    const QString key = trimmedName(name);
    for (RuleSet& s : sets)
        if (s.name == key)
            return &s;
    return nullptr;
}

int RuleLibrary::indexOf(const QString& name) const
{
    const QString key = trimmedName(name);
    for (int i = 0; i < int(sets.size()); ++i)
        if (sets.at(size_t(i)).name == key)
            return i;
    return -1;
}

QStringList RuleLibrary::names() const
{
    QStringList out;
    for (const RuleSet& s : sets)
        out.append(s.name);
    return out;
}

bool RuleLibrary::add(const RuleSet& set, QString* error)
{
    RuleSet s = set;
    s.name = trimmedName(s.name);
    if (s.name.isEmpty()) {
        if (error)
            *error = QStringLiteral("a rule set needs a name");
        return false;
    }
    if (byName(s.name)) {
        if (error)
            *error = QStringLiteral("a rule set named '%1' already exists").arg(s.name);
        return false;
    }
    sets.push_back(std::move(s));
    return true;
}

RuleResolution RuleLibrary::resolve(const QString& kind, const ScopeSubject& a,
                                   const ScopeSubject& b) const
{
    RuleResolution out;
    struct Best {
        const RuleSet* set;
        RuleResolution res;
    };
    std::vector<Best> found;
    int bestRulePriority = INT_MAX;

    // Phase 1 — specificity, inside each applied set, with S6's own code.
    for (const RuleSet& s : sets) {
        if (!s.applied)
            continue;
        RuleResolution r = s.rules.resolve(kind, a, b);
        out.disabled += r.disabled;
        // Which set a skipped rule belongs to is part of the information: with
        // several sets, "IsBGA was not evaluated" without the set name would be
        // unactionable.
        for (const QString& e : r.excluded)
            out.excluded.append(QStringLiteral("%1/%2").arg(s.name, e));
        if (!r.found)
            continue;
        bestRulePriority = std::min(bestRulePriority, r.priority);
        found.push_back({&s, std::move(r)});
    }
    if (found.empty())
        return out;

    // Best set first, insertion order among equals (stable): candidates are
    // read by a human, so the order is the set priority the editor shows.
    std::stable_sort(found.begin(), found.end(), [](const Best& x, const Best& y) {
        return x.set->priority < y.set->priority;
    });

    out.found = true;
    out.priority = bestRulePriority;
    for (const Best& f : found)
        if (f.res.priority == bestRulePriority)
            out.candidates.append(f.res.ruleName);

    std::vector<const Best*> top;
    for (const Best& f : found)
        if (f.res.priority == bestRulePriority)
            top.push_back(&f);

    if (top.size() == 1) {
        // One set holds the best rule: S6 semantics apply verbatim, including
        // a tie INSIDE that set — which stays a tie.
        const Best& w = *top.front();
        out.ruleName = w.res.ruleName;
        out.tied = w.res.tied;
        out.conflict = w.res.conflict;
        out.ruleSet = w.set->name;
        out.setPriority = w.set->priority;
        return out;
    }

    // Phase 2 — the sets are tied on specificity: their GLOBAL priority decides.
    const int bestSetPriority = top.front()->set->priority;
    std::vector<const Best*> winning;
    for (const Best* f : top) {
        if (f->set->priority == bestSetPriority) {
            winning.push_back(f);
            continue;
        }
        for (const QString& n : (f->res.tied.isEmpty() ? QStringList{f->res.ruleName} : f->res.tied))
            out.overridden.append(QStringLiteral("%1 [%2]").arg(n, f->set->name));
    }

    if (winning.size() == 1) {
        const Best& w = *winning.front();
        out.setDecided = true;
        out.ruleSet = w.set->name;
        out.setPriority = w.set->priority;
        out.ruleName = w.res.ruleName;
        out.tied = w.res.tied;
        out.conflict = w.res.conflict; // a tie inside the winning set is still a tie
        return out;
    }

    // Equal set priorities on top of equal specificity: no honest winner. Both
    // axes are named and nothing is picked by file order.
    out.conflict = true;
    out.ruleName.clear();
    out.setPriority = bestSetPriority;
    for (const Best* f : winning) {
        out.tiedSets.append(f->set->name);
        for (const QString& n : (f->res.tied.isEmpty() ? QStringList{f->res.ruleName} : f->res.tied))
            out.tied.append(n);
    }
    return out;
}

DesignRuleSet RuleLibrary::flatten() const
{
    std::vector<const RuleSet*> order;
    for (const RuleSet& s : sets)
        if (s.applied)
            order.push_back(&s);
    std::stable_sort(order.begin(), order.end(),
                     [](const RuleSet* x, const RuleSet* y) { return x->priority < y->priority; });
    DesignRuleSet out;
    for (const RuleSet* s : order)
        out.rules.insert(out.rules.end(), s->rules.rules.begin(), s->rules.rules.end());
    return out;
}

QString RuleLibrary::rulesHash(const QString& name) const
{
    const RuleSet* s = byName(name);
    if (!s)
        return QString();
    return sha256Hex(designRulesToJson(s->rules));
}

QString RuleLibrary::libraryHash() const { return sha256Hex(ruleLibraryToJson(*this)); }

// --------------------------------------------------------------------- json

QJsonObject ruleSetToJson(const RuleSet& set)
{
    QJsonObject o;
    o.insert(QStringLiteral("name"), set.name);
    o.insert(QStringLiteral("priority"), set.priority);
    o.insert(QStringLiteral("applied"), set.applied);
    o.insert(QStringLiteral("source"), set.source);
    o.insert(QStringLiteral("rules"),
             designRulesToJson(set.rules).value(QStringLiteral("rules")));
    return o;
}

RuleSet ruleSetFromJson(const QJsonObject& obj)
{
    RuleSet s;
    s.name = obj.value(QStringLiteral("name")).toString();
    s.priority = obj.value(QStringLiteral("priority")).toInt(1);
    s.applied = obj.value(QStringLiteral("applied")).toBool(true);
    s.source = obj.value(QStringLiteral("source")).toString();
    QJsonObject r;
    r.insert(QStringLiteral("rules"), QJsonValue(obj.value(QStringLiteral("rules"))));
    s.rules = designRulesFromJson(r);
    return s;
}

QJsonObject ruleLibraryToJson(const RuleLibrary& lib)
{
    QJsonArray setsJson;
    for (const RuleSet& s : lib.sets)
        setsJson.append(ruleSetToJson(s));
    QJsonObject out;
    out.insert(QStringLiteral("version"), 1);
    out.insert(QStringLiteral("ruleSets"), setsJson);
    return out;
}

RuleLibrary ruleLibraryFromJson(const QJsonObject& obj)
{
    RuleLibrary lib;
    for (const QJsonValue& v : obj.value(QStringLiteral("ruleSets")).toArray()) {
        RuleSet s = ruleSetFromJson(v.toObject());
        s.name = trimmedName(s.name);
        // A nameless record cannot be listed, exported or applied: it is kept
        // under a name that says where it came from rather than dropped.
        if (s.name.isEmpty())
            s.name = QStringLiteral("unnamed-%1").arg(int(lib.sets.size()) + 1);
        lib.sets.push_back(std::move(s));
    }
    return lib;
}

// ------------------------------------------------------------------ exports

QByteArray ruleSetExportText(const RuleSet& set)
{
    QJsonObject o;
    o.insert(QStringLiteral("format"), QStringLiteral("vikicad.ruleset"));
    o.insert(QStringLiteral("version"), 1);
    o.insert(QStringLiteral("name"), set.name);
    o.insert(QStringLiteral("priority"), set.priority);
    o.insert(QStringLiteral("source"), set.source);
    o.insert(QStringLiteral("rules"),
             designRulesToJson(set.rules).value(QStringLiteral("rules")));
    QByteArray text = QJsonDocument(o).toJson(QJsonDocument::Indented);
    while (text.endsWith('\n'))
        text.chop(1);
    text.append('\n');
    return text;
}

bool ruleSetImportText(const QByteArray& text, RuleSet& out, QString* error)
{
    QJsonParseError parse{};
    const QJsonDocument doc = QJsonDocument::fromJson(text, &parse);
    if (doc.isNull() || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("not a ruleset file: %1 (offset %2)")
                         .arg(parse.errorString())
                         .arg(parse.offset);
        return false;
    }
    const QJsonObject o = doc.object();
    const QString format = o.value(QStringLiteral("format")).toString();
    if (format != QLatin1String("vikicad.ruleset")) {
        if (error)
            *error = format.isEmpty()
                         ? QStringLiteral("not a ruleset file: no \"format\" field")
                         : QStringLiteral("not a ruleset file: format '%1'").arg(format);
        return false;
    }
    const int version = o.value(QStringLiteral("version")).toInt(0);
    if (version != 1) {
        if (error)
            *error = QStringLiteral("ruleset version %1 is not the version this build reads (1)")
                         .arg(version);
        return false;
    }
    RuleSet s = ruleSetFromJson(o);
    s.name = trimmedName(s.name);
    if (s.name.isEmpty()) {
        if (error)
            *error = QStringLiteral("the ruleset file carries no set name");
        return false;
    }
    out = std::move(s);
    return true;
}

// ------------------------------------------------------- document-level json

QJsonObject pcbDesignToJson(const NetClassSet& classes, const RuleLibrary& lib)
{
    return pcbDesignToJson(classes, lib, ClearanceMatrix());
}

QJsonObject pcbDesignToJson(const NetClassSet& classes, const RuleLibrary& lib,
                            const ClearanceMatrix& matrix)
{
    QJsonObject out;
    out.insert(QStringLiteral("version"), 2);
    out.insert(QStringLiteral("classes"), netClassesToJson(classes).value(QStringLiteral("classes")));
    // The flat union S6 read: kept so an older build still sees every rule of
    // the document. With one set it is exactly that set, in file order.
    out.insert(QStringLiteral("rules"),
               designRulesToJson(lib.flatten()).value(QStringLiteral("rules")));
    out.insert(QStringLiteral("ruleSets"),
               ruleLibraryToJson(lib).value(QStringLiteral("ruleSets")));
    // Only when there is one: a document with no matrix keeps the exact shape an
    // earlier build wrote, key for key.
    if (!matrix.empty())
        out.insert(QStringLiteral("clearanceMatrix"), matrix.toJson());
    return out;
}

void pcbDesignFromJson(const QJsonObject& obj, NetClassSet& classes, RuleLibrary& lib)
{
    ClearanceMatrix ignored;
    pcbDesignFromJson(obj, classes, lib, ignored);
}

void pcbDesignFromJson(const QJsonObject& obj, NetClassSet& classes, RuleLibrary& lib,
                       ClearanceMatrix& matrix)
{
    QJsonObject c;
    c.insert(QStringLiteral("classes"), QJsonValue(obj.value(QStringLiteral("classes"))));
    classes = netClassesFromJson(c);

    matrix = ClearanceMatrix::fromJson(obj.value(QStringLiteral("clearanceMatrix")).toObject());

    lib = RuleLibrary{};
    const QJsonArray setsJson = obj.value(QStringLiteral("ruleSets")).toArray();
    if (!setsJson.isEmpty()) {
        lib = ruleLibraryFromJson(obj);
        return;
    }
    // A .vkd written before rule sets: one applied set holding the flat rules.
    RuleSet legacy;
    legacy.name = QStringLiteral("board");
    legacy.priority = 1;
    legacy.applied = true;
    legacy.source = QStringLiteral("legacy .vkd: flat rules of version 1");
    QJsonObject r;
    r.insert(QStringLiteral("rules"), QJsonValue(obj.value(QStringLiteral("rules"))));
    legacy.rules = designRulesFromJson(r);
    if (!legacy.rules.empty())
        lib.sets.push_back(std::move(legacy));
}

} // namespace pcb
} // namespace viki
