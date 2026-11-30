#pragma once

#include <QString>
#include <QStringList>

#include <vector>

#include "pcb/Constraints.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// THE EFFECTIVE RULES OF ONE SUBJECT — the ordered answer the inspector shows,
// built from the resolution the kernel already performs so that the screen and
// the command line cannot disagree:
//
//   * every rule of an asked KIND that MATCHES the subject, in resolution order
//     (per-rule priority first, then set priority, then insertion order);
//   * every schematic directive that claims the subject, at its own rank;
//   * the WINNER, exactly as RuleLibrary::resolve (M5a) and resolveConstraint
//     (M5c) name it — this file decides nothing, it only lists what they decided
//     and says where each row comes from;
//   * a CONFLICT is carried as a conflict: both values, both origins, and the
//     winner when there is one. A tie picks nobody.
//
// WHAT IT ADDS to the command line: the ORIGIN of each row in one place — the
// set a pcb rule lives in, the class that makes it apply, the schematic entity
// that states a directive — which is what turns "rule 'Width 1' wins" into an
// answer a user can act on.
namespace viki {
namespace pcb {

enum class RuleOrigin {
    PcbRule = 0,  // a rule of the board's own rule library
    NetClass = 1, // a pcb rule whose scope names the subject's net class
    Schematic = 2, // a directive stated on the schematic (Constraints.h)
};

QString ruleOriginName(RuleOrigin o); // "pcb" | "class" | "schema"

struct EffectiveRuleRow {
    QString kind;   // "Width" | "Clearance" | "PolygonConnect"
    QString name;   // the rule's name, or the directive's label
    RuleOrigin origin = RuleOrigin::PcbRule;
    QString set;    // the set a pcb rule lives in (empty for a directive)
    int setPriority = 0; // that set's global priority (1 = highest)
    int rulePriority = 0; // the rule's own priority (1 = highest)
    int rank = 0;   // specificity rank: 3 net, 2 class, 1 component, 0 board-wide
    QString originText; // "pcb rule 'Width 1' in set 'altium-import' (set priority 1, rule priority 1)"
    QString scope;      // the scopes, in words: "InNet('+3V3') / All", "net +3V3", "class Power"
    QString value;      // "0.3000 mm" when the row carries a length for this kind
    bool applied = true;  // the set is in force (a staged set is listed, not consulted)
    bool eligible = true; // the scopes matched this subject
    bool winner = false;
    bool conflict = false;
    QString note; // "disabled" | "scope not evaluated: IsBGA" | "set staged" | the conflict reason

    // The directive's entity and value, for a Schematic row: what marks the
    // winner in the panel and what an edit gesture would need to name.
    EntityId directive = 0;
    double mm = 0.0;
    int order = 0; // file order, the last tie-breaker of the resolution order
};

// The kinds the inspector asks about for a subject — the same set PCBRULES
// resolves, named here once so the panel and the command never drift.
QStringList inspectorKinds(bool isPad);

// Every row of one kind for one subject, in resolution order.
std::vector<EffectiveRuleRow> effectiveRuleRows(const NetClassSet& classes,
                                                const RuleLibrary& lib,
                                                const SchConstraintSet& sch,
                                                const QString& kind, const ScopeSubject& a,
                                                const ScopeSubject& b = ScopeSubject());

// The same, for every kind of inspectorKinds(a.isPad), kinds in order.
std::vector<EffectiveRuleRow> effectiveRuleRows(const NetClassSet& classes,
                                                const RuleLibrary& lib,
                                                const SchConstraintSet& sch,
                                                const ScopeSubject& a,
                                                const ScopeSubject& b = ScopeSubject());

// "Width: rule 'Width 1' of set 'board' wins 0.3000 mm" — one line per kind, the
// same sentence the inspector marks in bold. Empty when nothing applies.
QString effectiveRowSummary(const std::vector<EffectiveRuleRow>& rows, const QString& kind);

// WHICH SUBJECT the inspector is showing. SESSION state, like the query mask and
// the cross-selection: it dies with the run and never enters the .vkd. It exists
// so the panel and the command line answer the SAME question — `PCBRULE INSPECT
// NET +3V3` sets it and prints the rows, the panel reads it and shows the same
// rows in a table. A canvas selection fills it from the object under the mouse
// when no command has named a subject.
struct RuleInspection {
    bool active = false;
    QString net;
    QString component;
    QString pad;
    int layer = 0;
    bool isPad = false;
    QString source; // "PCBRULE INSPECT" / "canvas selection"

    // The scope subject, with the class resolved from `classes`.
    ScopeSubject subjectFor(const NetClassSet& classes) const;

    // "net '+3V3' · class 'Power' · layer TOP" — the panel's title line.
    QString describe(const NetClassSet& classes) const;
};

} // namespace pcb
} // namespace viki
