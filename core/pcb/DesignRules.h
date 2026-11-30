#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "pcb/NetClass.h"

// Design rules of an imported Altium board (Rules6) — first-class objects.
//
// A .PcbDoc writes each rule as an ASCII property record: RULEKIND (what the
// rule constrains), NAME, ENABLED, PRIORITY, NETSCOPE (AnyNet / DifferentNets),
// SCOPE1EXPRESSION + SCOPE2EXPRESSION (the query language the rule applies to),
// LAYER + LAYERKIND, and then the rule's own parameters. Measured on the two
// reference S5M0 boards: 37 rules on S5M0PCBA1, 38 on S5M0PCBB1, in 33 distinct
// RULEKINDs.
//
// Parameters are kept as (name, raw text) pairs, in file order, and TYPED ONLY
// WHERE THE FILE TYPES THEM: a value carrying a length suffix (mil / mm / in)
// is a length and gets its millimetres computed; everything else (counts,
// enums, booleans, ratios, per-layer tables) keeps its raw text and is read
// through raw()/flag()/integer(). No value is ever guessed into a number.
//
// Resolution is by SPECIFICITY, the way Altium ranks rules — and a tie is
// reported, never averaged:
//   * PRIORITY 1 is the highest, as in the Altium rule editor;
//   * a rule is a candidate when its KIND matches, it is ENABLED, and BOTH of
//     its scope expressions match the subject(s) asked about;
//   * the winner is the candidate with the lowest PRIORITY number; when
//     several candidates share that number the resolution is AMBIGUOUS and
//     every tied rule is named.
//
// WHAT IS NOT SUPPORTED IS NAMED. The scope language is a query language; this
// model evaluates only the subset the reference boards use and that is
// unambiguous without a full board model:
//     All · IsPad · IsVia · IsTrack · IsFill · IsRegion
//     InNet('a'[,'b']) · InNetClass('X') · InComponent('D1') ·
//     InComponentClass('X')
// Any other function (IsBGA, IsSOIC, IsLCC, (CompPinCount < 5), OnLayer(...))
// makes the rule NOT a candidate and puts its expression in the resolution's
// `excluded` list with the function name — so a rule that was skipped for
// being unsupported is visible, never silently dropped and never a silent
// match.
//
// The LAYER / LAYERKIND fields are preserved verbatim but do not restrict
// eligibility in v1: on both reference boards the only rules that matter for
// clearance and width are board-wide (SCOPE1=SCOPE2=All), so a layer test would
// add a guess without adding a fact. This limitation is reported by the
// callers, not hidden.
namespace viki {
namespace pcb {

struct RuleParam {
    QString name;
    QString raw;
    bool isLength = false; // the value carried mil/mm/in
    double mm = 0.0;       // meaningful only when isLength
};

struct DesignRule {
    int recordTag = 0; // the u16 tag that prefixes this record in Rules6
    QString kind;      // RULEKIND, exactly as spelled by the file
    QString name;
    bool enabled = true;
    int priority = 1; // 1 = highest
    QString netScope; // AnyNet / DifferentNets
    QString scope1;
    QString scope2;
    QString layerKind; // SameLayer / ...
    QString layerName; // LAYER as written (TOP / UNKNOWN / ...)
    QString uniqueId;
    QString comment;
    // Every key that is not a common record key, in file order — so a
    // parameter this model has no rule of thumb for is still carried, whole.
    std::vector<RuleParam> params;

    const RuleParam* param(const QString& name) const;
    QString raw(const QString& name) const;
    double mm(const QString& name, double fallback = 0.0) const;
    bool flag(const QString& name, bool fallback = false) const;
    int integer(const QString& name, int fallback = 0) const;
};

// The object(s) a scope expression is evaluated against.
struct ScopeSubject {
    QString net;
    QString netClass;       // resolved class of `net`, if any
    QString component;      // designator
    QString componentClass;
    bool isPad = false;
    bool isVia = false;
    bool isTrack = false;
    bool isFill = false;
    bool isRegion = false;
    bool isComponent = false;
    int layer = 0;          // Altium layer number, 0 = unknown
};

struct ScopeMatch {
    bool supported = false; // the expression belongs to the evaluated subset
    bool match = false;
    QString function;       // "All", "IsPad", "InNet", "InComponentClass", ...
};

ScopeMatch evaluateScope(const QString& expression, const ScopeSubject& subject);

// WHY one rule of a kind did or did not take part, for one subject — the list
// the rules inspector shows. A verdict is one of the five below and nothing
// else: no rule is invented, no expression is guessed. `Match` rows are exactly
// the ones DesignRuleSet::resolve calls its candidates (a test pins that).
enum class RuleVerdict {
    Match = 0,     // kind matches, enabled, both scopes matched
    NoMatch = 1,   // kind matches and enabled, but a scope did not match
    Unsupported = 2, // a scope expression is outside the evaluated subset
    Disabled = 3,  // the rule is switched off
    OtherKind = 4, // this rule is not of the kind asked about
};

QString ruleVerdictName(RuleVerdict v); // "match" | "no-match" | "unsupported" | ...

struct RuleVerdictRow {
    const DesignRule* rule = nullptr;
    RuleVerdict verdict = RuleVerdict::OtherKind;
    QString unsupported; // the scope expression outside the subset (Unsupported)
};

struct RuleResolution {
    bool found = false;
    bool conflict = false;
    QString ruleName;      // the winner, or the first tied rule when conflict
    int priority = 0;
    QStringList tied;      // names sharing the winning priority (2+ = conflict)
    QStringList candidates;  // every matching rule, best-first
    QStringList excluded;    // rules of this kind dropped for an unsupported scope
    int disabled = 0;        // rules of this kind that are disabled

    // Filled in by RuleLibrary::resolve (pcb/RuleSets.h); empty when the answer
    // comes from a bare DesignRuleSet, so S6 callers see exactly what they saw.
    QString ruleSet;       // the set the winning rule belongs to
    int setPriority = 0;   // that set's global priority (1 = highest)
    bool setDecided = false;  // the set priority is what broke the tie
    QStringList tiedSets;  // sets still tied at the winning set priority
    QStringList overridden; // "rule [set]" lost to the winning set's priority
};

struct DesignRuleSet {
    std::vector<DesignRule> rules; // file order

    bool empty() const { return rules.empty(); }
    int size() const { return int(rules.size()); }
    int countOf(const QString& kind) const;
    QStringList kinds() const; // first-seen order
    const DesignRule* byName(const QString& name) const;
    // Non-const twin, for pcb/RuleEdit.h (in-place edit of a value / a flag).
    DesignRule* byName(const QString& name);

    // One row per rule of the set, in FILE ORDER, with the verdict resolve()
    // would reach for that rule (see RuleVerdict). The caller that wants only
    // the candidates filters on Match.
    std::vector<RuleVerdictRow> verdicts(const QString& kind, const ScopeSubject& a,
                                         const ScopeSubject& b = ScopeSubject()) const;

    RuleResolution resolve(const QString& kind, const ScopeSubject& a,
                           const ScopeSubject& b = ScopeSubject()) const;

    // "Clearance 1 · Width 1 · ..." — the summary a report prints.
    QStringList kindCounts() const;
};

QJsonObject designRulesToJson(const DesignRuleSet& set);
DesignRuleSet designRulesFromJson(const QJsonObject& obj);

// Builders the format readers use: one parameter with its value typed the way
// the file typed it (a length iff it carried a unit), and the predicate that
// tells a rule's OWN parameters from the common record keys.
RuleParam makeRuleParam(const QString& name, const QString& raw);
bool isDesignRuleCommonKey(const QString& key);

// The whole PCB design model (classes + rules) as ONE document-level object:
// this is what the importer attaches to the drawing and what the .vkd keeps in
// its `meta` table under the key "pcb_design".
QJsonObject pcbDesignToJson(const NetClassSet& classes, const DesignRuleSet& rules);
void pcbDesignFromJson(const QJsonObject& obj, NetClassSet& classes, DesignRuleSet& rules);

} // namespace pcb
} // namespace viki
