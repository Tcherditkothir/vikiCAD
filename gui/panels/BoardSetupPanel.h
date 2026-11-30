#pragma once

#include <QJsonObject>
#include <QWidget>

#include "doc/Document.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/RuleSets.h"

class QLabel;
class QListWidget;
class QTabWidget;
class QTableWidget;

namespace viki {

class CommandProcessor;
class CommandContext;

// BOARD SETUP — the screen counterpart of `PCBRULES`, `RULESET`, `PCBCLEARANCE`
// and `PCBCONSTRAINT`, and the answer to "where do I edit my DRC rules".
//
// It SHOWS the document's design model and EDITS it; it never resolves a rule.
// Every gesture is submitted as the command line's own command through the one
// CommandProcessor (PCBRULE / PCBCLASS / RULESET / PCBCLEARANCE), so the panel,
// the command bar and an agent over IPC all take the same path, and one undo
// takes a gesture back.
//
// Tabs, in the order the question is asked:
//   1. Stack        the layer stack as the board is built (paint order)
//   2. Net classes  every class, its family, its tag, its MEMBERS (add / remove)
//   3. Rule sets    the sets with their GLOBAL priority (editable in place), the
//                   applied/staged state, and the rules of the selected set with
//                   their per-rule priority, enabled flag and values (editable)
//   4. Clearance    the matrix as a grid of object-type pairs, a cell per pair
//                   (empty = the matrix does not name that pair), edited in place
//   5. From schema  the schematic's own directives — shown in a DIFFERENT ink than
//                   the board's rules, because they are a different origin
//
// The counters in the header are the numbers `PCBRULES` prints, verbatim: a
// screenshot and a command line have to agree or one of them is wrong.
class BoardSetupPanel : public QWidget {
    Q_OBJECT
public:
    explicit BoardSetupPanel(QWidget* parent = nullptr);

    void attach(Document* doc, CommandContext* ctx, CommandProcessor* processor);
    void refresh();

    // The panel's OWN state, for the IPC method `boardsetup state`: the numbers
    // the screenshot shows, as JSON, so a harness can compare them with what
    // `PCBRULES` prints instead of trusting an OCR of pixels.
    QJsonObject stateJson() const;
    // Select the tab a capture should show (0 Stack, 1 Net classes, 2 Rule sets,
    // 3 Clearance, 4 From schema).
    void showTab(int index);

    // The gestures, as public calls: the widgets below are a thin face over
    // these, so the same path is what a scripted caller exercises. Each returns
    // what the command line returned (ok), and one UNDO undoes it.
    bool setRuleValue(const QString& set, const QString& rule, const QString& param,
                      const QString& value);
    bool setRuleEnabled(const QString& set, const QString& rule, bool on);
    bool setSetPriority(const QString& set, int priority);
    bool addMember(const QString& className, const QString& member);
    bool removeMember(const QString& className, const QString& member);
    bool setClearance(const QString& pair, double mm); // "pad/track"
    bool clearClearance(const QString& pair);

signals:
    void designChanged();          // the model moved: refresh the rest of the UI
    void feedback(const QString& message);

private:
    bool submit(const QString& line);
    void refreshHeader();
    void refreshStack();
    void refreshClasses();
    void refreshSets();
    void refreshRules();
    void refreshMatrix();
    void refreshSchema();
    void ruleCellChanged(int row, int column);
    void setCellChanged(int row, int column);
    void matrixCellChanged(int row, int column);
    void classContextMenu(const QPoint& pos);
    void ruleContextMenu(const QPoint& pos);
    void matrixContextMenu(const QPoint& pos);
    QString selectedClassName() const;
    QString selectedSetName() const;

    Document* m_doc = nullptr;
    CommandContext* m_ctx = nullptr;
    CommandProcessor* m_processor = nullptr;

    QLabel* m_header = nullptr;
    QTabWidget* m_tabs = nullptr;
    QTableWidget* m_stackTable = nullptr;
    QTableWidget* m_classTable = nullptr;
    QListWidget* m_memberList = nullptr;
    QTableWidget* m_setTable = nullptr;
    QTableWidget* m_ruleTable = nullptr;
    QTableWidget* m_matrixTable = nullptr;
    QTableWidget* m_schTable = nullptr;

    // Set once while a programmatic refresh fills the tables: a cellChanged fired
    // by refresh() must never be mistaken for a user's edit (the trap that makes
    // a panel submit its own state back as a command).
    bool m_refreshing = false;

    // The model, as last read — what the tables display between refreshes.
    pcb::NetClassSet m_classes;
    pcb::RuleLibrary m_lib;
    pcb::ClearanceMatrix m_matrix;
};

} // namespace viki
