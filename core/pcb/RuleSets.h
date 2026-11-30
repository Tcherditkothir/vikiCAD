#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

#include "pcb/ClearanceMatrix.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"

// Named, reusable RULE SETS — the Altium "Rule Set" made first-class, with a
// global priority between sets (the gap R1 left open: KiCad 9 has net classes
// and per-rule priority, but no reusable, exportable set of rules).
//
// MODEL. A RuleSet is a NAME, a GLOBAL PRIORITY (1 = highest, as in the Altium
// rule editor), an APPLIED flag, a free-text SOURCE, and a whole DesignRuleSet
// (pcb/DesignRules.h) — so a rule keeps every field the file gave it. A
// RuleLibrary is an ordered collection of sets; order is insertion order, which
// is what the file and the .vkd preserve.
//
// RESOLUTION — two explicit phases, the winner always NAMED, never averaged:
//
//   phase 1, SPECIFICITY (S6 behaviour, unchanged): each applied set resolves
//   on its own with DesignRuleSet::resolve — kind match, enabled, both scopes
//   match, lowest per-rule PRIORITY wins, and a tie *inside* one set stays a
//   tie and is reported as such.
//
//   phase 2, SET PRIORITY: when two or more sets hand back a rule of the SAME
//   specificity (the same per-rule priority, both from phase 1), the set with
//   the lowest global priority wins, and the rule it displaced is named in
//   RuleResolution::overridden. If the best sets are themselves tied on global
//   priority there is no honest winner: both axes are named, nothing is
//   chosen by file order.
//
// So a per-rule priority is still "which rule of this set", and the set
// priority is only ever consulted when that question has no answer.
//
// APPLIED vs STAGED. Only applied sets take part in resolution. A set read from
// a board or from a .vkd is applied; a set brought in by `RULESET IMPORT` is
// STAGED (applied = false) so that importing a file changes nothing until the
// user says `RULESET APPLY`. Staged sets are still listed, shown and exported.
//
// SERIALISATION. Two formats, both JSON text, no private binary:
//   * the document's `meta.pcb_design` (written by NativeStore, read back by
//     PCBRULES / PCBDRC / RULESET) gets a `ruleSets` array and version 2, and
//     KEEPS the flat `rules` array of S6 — the union of every set in set
//     priority order — so a .vkd written here still reads in an S6 build. A
//     .vkd that has only the flat array (S6 or older) is lifted into ONE set
//     named "board" when read.
//   * the interchange file (RULESET EXPORT / IMPORT) is one set: name,
//     priority, source, rules — with `format` and `version` at the top. It is
//     written indented (a human reads it), and export → import → export is
//     byte-identical: the hash of the rules before and after an import is the
//     same sha256, which is what the two-document proof compares.
//
// WHAT THIS IS NOT. The set priority is not a rule; it never changes a
// measurement. Layer scoping and the full scope query language are still
// outside the evaluated subset (see DesignRules.h) and are reported by the
// callers, not silently folded in.
namespace viki {
namespace pcb {

struct RuleSet {
    QString name;
    int priority = 1;     // global set priority, 1 = highest
    bool applied = true;  // consulted by RuleLibrary::resolve when true
    QString source;       // free text: "altium-import", "file <path>", ...
    DesignRuleSet rules;
};

struct RuleLibrary {
    std::vector<RuleSet> sets; // insertion order, preserved by the .vkd

    bool empty() const { return sets.empty(); }
    int size() const { return int(sets.size()); }
    int appliedCount() const;
    int ruleCount(bool appliedOnly = false) const;

    const RuleSet* byName(const QString& name) const;
    RuleSet* byName(const QString& name);
    int indexOf(const QString& name) const;
    QStringList names() const; // insertion order

    // Adds a set, refusing an empty name or a name already taken by another
    // set (error names the collision). Replacing is `RuleSet& slot = *byName`.
    bool add(const RuleSet& set, QString* error = nullptr);

    // The two-phase resolution described above.
    RuleResolution resolve(const QString& kind, const ScopeSubject& a,
                           const ScopeSubject& b = ScopeSubject()) const;

    // Every applied rule, set priority order then insertion order — what an S6
    // reader would see. Duplicate NAMES across sets are kept as they are; the
    // library's own resolve() is what distinguishes them.
    DesignRuleSet flatten() const;

    // sha256 (hex) of the canonical JSON of a set's rules — the number the
    // import/export proof compares. Empty name or unknown set gives "".
    QString rulesHash(const QString& name) const;
    QString libraryHash() const; // every set with its name, priority and rules
};

QJsonObject ruleSetToJson(const RuleSet& set);
RuleSet ruleSetFromJson(const QJsonObject& obj);
QJsonObject ruleLibraryToJson(const RuleLibrary& lib);
RuleLibrary ruleLibraryFromJson(const QJsonObject& obj);

// One set as readable JSON text (indented, trailing newline) and back.
QByteArray ruleSetExportText(const RuleSet& set);
bool ruleSetImportText(const QByteArray& text, RuleSet& out, QString* error);

// The document-level design model, extended: `version` 2, `classes`, the flat
// `rules` union S6 reads, and `ruleSets`. Reading a v1 object (no `ruleSets`)
// gives one applied set named "board".
QJsonObject pcbDesignToJson(const NetClassSet& classes, const RuleLibrary& lib);
void pcbDesignFromJson(const QJsonObject& obj, NetClassSet& classes, RuleLibrary& lib);

// The same document, carrying the CLEARANCE MATRIX (pcb/ClearanceMatrix.h) under
// its own `clearanceMatrix` key — written only when the matrix is non-empty, so
// a document that has none keeps the exact shape written before M5b. A build
// that does not know the key ignores it, which is what keeps the .vkd readable
// in both directions.
QJsonObject pcbDesignToJson(const NetClassSet& classes, const RuleLibrary& lib,
                            const ClearanceMatrix& matrix);
void pcbDesignFromJson(const QJsonObject& obj, NetClassSet& classes, RuleLibrary& lib,
                       ClearanceMatrix& matrix);

// The name an imported Altium board files its rules under.
extern const char* const kAltiumImportSetName;

} // namespace pcb
} // namespace viki
