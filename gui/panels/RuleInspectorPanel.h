#pragma once

#include <QJsonObject>
#include <QWidget>

#include <vector>

#include "doc/Document.h"
#include "pcb/EffectiveRules.h"

class QLabel;
class QTableWidget;

namespace viki {

class CommandContext;

// EFFECTIVE RULES — the screen version of what `PCBRULES NET` and
// `PCBCONSTRAINT SHOW NET` name, in the order the resolution walked it:
//
//   * one row per rule that CLAIMS the subject, per-rule priority first, then the
//     set priority, then file order — the ladder of pcb/EffectiveRules.h, which
//     is RuleLibrary::resolve (M5a) plus resolveConstraint (M5c);
//   * each row carries its ORIGIN: a pcb rule of a named set, a pcb rule that
//     applies through a net class, or a directive stated on the schematic;
//   * the WINNER is marked in the row and repeated in the summary line below;
//   * a CONFLICT is a red row with both origins in the note, never a warning
//     buried in a log.
//
// The subject is SESSION state in the CommandContext: `PCBRULE INSPECT NET <net>`
// sets it and prints the same rows, and a canvas selection fills it when no
// command has named one. The panel resolves nothing itself.
class RuleInspectorPanel : public QWidget {
    Q_OBJECT
public:
    explicit RuleInspectorPanel(QWidget* parent = nullptr);

    void attach(Document* doc, CommandContext* ctx);

    // Follows the canvas selection when it holds exactly one object with a net;
    // otherwise keeps whatever subject the command line last named.
    void refresh();

    QJsonObject stateJson() const;

private:
    void rebuild();

    Document* m_doc = nullptr;
    CommandContext* m_ctx = nullptr;

    QLabel* m_subject = nullptr;
    QTableWidget* m_table = nullptr;
    QLabel* m_summary = nullptr;

    std::vector<pcb::EffectiveRuleRow> m_rows;
    QStringList m_kinds;
};

} // namespace viki
