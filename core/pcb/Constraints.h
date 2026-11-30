#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "doc/Document.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// CONSTRAINTS STATED ON THE SCHEMATIC, CARRIED BY THE PROJECT DOCUMENT — the
// third and last gap R1 left open against KiCad 9
// (docs/manques-altium-vs-kicad9-2026-11-29.md). In Altium the Constraint
// Manager opens FROM THE SCHEMATIC and the constraints travel down to the PCB
// by ECO; in KiCad 9 the Board Setup is a PCB-side dialog and a schematic can
// only say which net class a wire belongs to.
//
// MODEL. A directive is an ordinary schematic entity (a TextEntity the user can
// see, INSPECT and delete) whose extra() bag carries four tags, exactly like the
// `sch.role` / `sch.comp` tags the format importers already leave:
//
//     sch.constraint          "width" | "clearance"
//     sch.constraint.target   "net" | "class" | "component"
//     sch.constraint.name     the net name, net class name or designator
//     sch.constraint.mm       the value, in millimetres
//
// Nothing is written back into a .SchDoc: the directive lives in the project's
// own model, so a document imported from a read-only .SchDoc keeps that file
// byte-identical (the test hashes it before and after).
//
// TRANSPORT. The directive is an entity of the project document; the .vkd IS
// the project, so a save/open carries it to the board side with no ECO, no
// separate transfer command and nothing to keep in sync by hand. There is no
// second copy of a constraint anywhere.
//
// RESOLUTION — specificity first, then SOURCE, and every disagreement NAMED:
//
//   rank 3  a directive on ONE NET           / a pcb rule scoped InNet(...)
//   rank 2  a directive on a NET CLASS       / a pcb rule scoped InNetClass(...)
//   rank 1  a directive on a COMPONENT       / a pcb rule scoped InComponent(...)
//   rank 0  (pcb only) a board-wide rule — SCOPE1 = SCOPE2 = All
//
//   * the higher rank wins. A net directive really is more specific than a
//     board-wide rule, and a net-scoped PCB rule really is more specific than a
//     class-wide schematic directive: the ladder cuts both ways, so this is not
//     "the schematic always wins";
//   * at EQUAL rank the schematic wins — a project's stated intent is the
//     specification, the board rule is its current implementation — and the
//     reason says exactly that;
//   * whenever the two values DIFFER the result is a CONFLICT carrying both
//     values, both origins and the winner with its reason. There is no
//     "merge", no averaging, no silent last-writer;
//   * two schematic directives at the same rank with different values are a TIE:
//     both are named, neither is picked. The board rule (if any) keeps applying
//     and the tie is reported. Equal values are agreement, not a conflict.
//
// WHAT THIS IS NOT. v1 applies WIDTH in the DRC (the card's proof). A CLEARANCE
// directive is resolved, reported by the Constraint Manager and NOT yet fed to
// the clearance check, which still answers pair by pair (S6 / M5b chain) — the
// caller says so instead of pretending. Via style, plane connect and the rest of
// the rule vocabulary stay outside the directive model, named as unsupported
// rather than folded into a number.
namespace viki {
namespace pcb {

// The tag names, in one place: the command writes them, harvest reads them, the
// test asserts on them literally.
extern const char* const kConstraintTag;
extern const char* const kConstraintTargetTag;
extern const char* const kConstraintNameTag;
extern const char* const kConstraintMmTag;

// A supported constraint kind, or empty when the word is not one. Accepts
// upper/lower case ("WIDTH" / "width").
QString constraintKind(const QString& word);
// The design-rule kind a constraint kind is resolved against ("Width",
// "Clearance") and the rule parameter that carries its value ("MINLIMIT",
// "GAP"). Empty for an unsupported kind.
QString constraintRuleKind(const QString& kind);
QString constraintRuleParam(const QString& kind);

// How wide a rule's claim is, in the ladder's own terms: 3 = one net,
// 2 = a net class, 1 = a component, 0 = board-wide (SCOPE = All, or an
// expression this model cannot read). Public so the inspector shows the rank
// the resolution actually used instead of computing a second one.
int scopeRank(const QString& scope1, const QString& scope2);

struct SchConstraint {
    QString kind;       // "width" | "clearance"
    QString targetKind; // "net" | "class" | "component"
    QString target;
    double mm = 0.0;
    EntityId entity = 0; // the entity carrying the tags
    QString label;       // that entity's own text, for a report

    int rank() const;    // 3 net, 2 class, 1 component, 0 otherwise
    QString origin() const; // "net +3V3" / "class Power" / "component U1"
    QString text() const;   // "width >= 0.3000 mm on net +3V3 (entity 42)"
};

struct SchConstraintSet {
    std::vector<SchConstraint> items;

    bool empty() const { return items.empty(); }
    int size() const { return int(items.size()); }
    int countOf(const QString& kind) const;
    QStringList kinds() const; // first-seen order

    // Every directive of `kind` that claims this subject, most specific first
    // (rank, then placement order). Empty when none does.
    std::vector<const SchConstraint*> forSubject(const QString& kind, const QString& net,
                                                 const QString& netClass,
                                                 const QString& component) const;
};

// Reads every `sch.constraint` tag bag in the document, in draw order. Pure.
SchConstraintSet harvestSchConstraints(const Document& doc);

// Human report of what the document states, one line per directive.
QString constraintsToText(const SchConstraintSet& set, const QString& source);

enum class ConstraintOrigin { None, Schema, PcbRule };

struct EffectiveConstraint {
    bool found = false;
    QString kind;
    double mm = 0.0;
    ConstraintOrigin origin = ConstraintOrigin::None;
    // "schematic directive on net +3V3 (entity 42)" /
    // "pcb rule 'Width 1' in set 'altium-import'"
    QString originText;
    QString rule;    // the pcb rule that answered, when one did
    QString ruleSet; // the set it came from
    EntityId directive = 0;
    int schemaRank = 0;
    int pcbRank = 0;

    // Named disagreement — never a silent merge.
    bool conflict = false;
    double otherMm = 0.0;   // the losing value
    QString otherOrigin;    // the losing origin, in words
    QString winner;         // "schema" | "pcb" | "" (a tie picks nobody)
    QString reason;
    QStringList tied;       // two directives at the same rank, different values
};

// Resolves one kind for one subject against BOTH sides: the document's
// schematic directives and the board's rule library. The answer names its
// origin; a disagreement between the sides is a conflict with a named winner.
EffectiveConstraint resolveConstraint(const SchConstraintSet& sch, const RuleLibrary& rules,
                                       const NetClassSet& classes, const QString& kind,
                                       const ScopeSubject& subject);

// One line (two when there is a conflict) — what the Constraint Manager prints
// for one kind of one subject.
QStringList effectiveToText(const EffectiveConstraint& ec, const QString& indent = QStringLiteral("    "));

} // namespace pcb
} // namespace viki
