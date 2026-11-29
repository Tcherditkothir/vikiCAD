#pragma once

#include <map>
#include <vector>

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// S3.3 — annotation of a schematic sheet (ANNOTATE).
//
// The bar this implements is Altium's, not KiCad's: re-annotating a sheet must
// NOT renumber what is already numbered. A designator that is unique on the
// sheet and well formed for its prefix is final — adding a component, deleting
// one, or annotating twice never moves it. What the pass does change:
//
//   * an UNNUMBERED component ("" / "C?" / "?") gets the smallest free number
//     of its prefix, so a deleted R5 is reused by the next resistor rather than
//     pushing every designator after it;
//   * a DUPLICATE keeps its first occurrence in DRAW ORDER (the deterministic
//     order — it is the insertion order, and it is what the .vkd persists) and
//     every later occurrence gets the smallest free number. The S5M0 sheets
//     carry two C118; that is the case this exists for.
//
// Nothing here is a guess: the component is an InsertEntity whose block
// definition carries typed pins (the S3.1 symbol, see sch/SymbolLib.h), the
// prefix comes from the designator itself when it has one, else from the symbol
// library index, else "U".
namespace viki {
namespace sch {

// "C118" -> prefix "C", number 118, numbered = true. "C?" / "" / "?" ->
// numbered = false, prefix = the letters (possibly empty).
struct DesignatorParts {
    QString prefix;
    int number = 0;
    bool numbered = false;
};
DesignatorParts splitDesignator(const QString& designator);

// One component as the pass saw it. `before` and `after` are the designators on
// either side of the pass; `reason` says why a change happened.
struct AnnotateItem {
    EntityId id = kInvalidEntityId;
    QString block;    // symbol name (block definition)
    QString prefix;
    QString before;
    QString after;
    bool changed = false;
    QString reason;   // "new" | "duplicate" | ""
};

// A designator spelled by more than one component, before the pass.
struct AnnotateConflict {
    QString designator;
    std::vector<EntityId> ids; // draw order; the first one keeps the number
};

struct AnnotateOptions {
    QString prefix;      // only components of this prefix (empty = every one)
    bool dryRun = false; // report, change nothing
};

struct AnnotateResult {
    bool ok = true;
    QString error;
    std::vector<AnnotateItem> items;      // every component considered, draw order
    std::vector<AnnotateConflict> duplicates; // before the pass
    int components = 0;
    int assigned = 0;          // components that had no number
    int duplicatesResolved = 0;
    int renamed = 0;           // designators actually changed
    int unchanged = 0;
    bool dryRun = false;
    QStringList notes;         // human lines, printed by the command layer
};

// Runs the pass. One journaled transaction ("ANNOTATE") when something changes;
// nothing is opened for a dry run or a pass that changes nothing.
AnnotateResult annotate(Document& doc, const AnnotateOptions& opt = {});

// designator -> the ids spelling it, in draw order (duplicates included).
// The read-only half of the pass, used by the report and by the tests.
std::map<QString, std::vector<EntityId>> designatorsByRef(const Document& doc);

// True when the entity is a schematic component (InsertEntity of a block that
// carries typed pins). Shared with sch/Props.h so "what is a component" has one
// answer.
bool isComponentInsert(const Document& doc, const Entity& e);

} // namespace sch
} // namespace viki
