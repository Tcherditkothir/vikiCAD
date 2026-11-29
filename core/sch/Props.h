#pragma once

#include <vector>

#include <QString>
#include <QStringList>

#include "doc/Document.h"

// S3.3 — the ELECTRICAL properties of a schematic selection, and their edit.
//
// This is the model behind the properties dock and the `SCHPROPS` / `SETPROP`
// verbs, so the panel, the CLI and the IPC show and change the same thing —
// one implementation, three faces (the channel parity this repository treats
// as a contract).
//
// A component is an InsertEntity of a block carrying typed pins (sch/Annotate.h
// answers that question). Its designator / value / footprint are the INSERT
// attributes S3.1 already writes; they are NOT copied into extra(), so a reader
// never sees two truths.
//
// The net class and the applicable rule are READ from the design model S6 left
// on the document (pcb::NetClassSet / pcb::DesignRuleSet, `"pcb_design"`). They
// are display-only here: changing a net class is an edit of the CLASS, not of
// the component, and this card does not pretend otherwise.
namespace viki {
namespace sch {

// The writable fields of a component.
enum class SchField { Value, Designator, Footprint, Symbol };
QString schFieldName(SchField f);          // "value", "designator", ...
QString schFieldLabel(SchField f);         // "Valeur", as the dock shows it
bool schFieldFromName(const QString& name, SchField* out);
bool schFieldEditable(SchField f);         // Symbol is read-only (it IS the block)

struct ComponentProps {
    EntityId id = kInvalidEntityId; // the InsertEntity
    QString symbol;                 // block name — the "type of component"
    QString designator;
    QString value;
    QString footprint;
    int pins = 0;
    // Connectivity (S2) and the board's design model (S6). Empty when the
    // document carries no netlist / no design model — never invented.
    QString net;        // the first net the component hangs on
    QString netClass;   // resolved class of that net ("" = none)
    QString ruleKind;   // "Width" / "Clearance" — the rule that applies
    QString ruleName;   // the winning rule's name ("" = none)
    QString ruleNote;   // ambiguity / conflict, spelled out
};

struct SchPropSet {
    std::vector<ComponentProps> items;
    int skipped = 0;         // selected entities that are not components
    QStringList notes;       // what could not be resolved, in words
    bool hasDesign = false;  // the document carries a pcb_design model

    // True when every component shares the field's text (and there is at least
    // one). `common` receives it; "" when mixed.
    bool homogeneous(SchField f, QString* common = nullptr) const;
};

// Reads the electrical properties of `ids`, in the order given. Pure.
SchPropSet readSchProps(const Document& doc, const std::vector<EntityId>& ids);

struct SchPropEdit {
    bool ok = false;
    QString error;
    int components = 0; // components in the selection
    int changed = 0;    // components whose value actually changed
    int skipped = 0;    // selected entities that are not components
    QString before;     // the common value before ("" when mixed)
    QString after;
    QStringList notes;
};

// Applies `value` to `field` on every selected component, in ONE journaled
// transaction ("EDIT <FIELD>") — so a single undo takes the whole group edit
// back. Components already holding the value are not touched, and a selection
// that changes nothing opens no transaction at all (an empty undo step is a bad
// answer to `ctrl+z`). A designator that would duplicate another component's
// (outside the selection) is refused, not stored.
SchPropEdit setSchProp(Document& doc, const std::vector<EntityId>& ids, SchField field,
                       const QString& value);

} // namespace sch
} // namespace viki
