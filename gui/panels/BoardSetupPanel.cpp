#include "BoardSetupPanel.h"

#include <QFont>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

#include "cmd/CommandContext.h"
#include "cmd/CommandProcessor.h"
#include "doc/GerberRole.h"
#include "pcb/Constraints.h"
#include "pcb/RuleEdit.h"
#include "pcb/RuleSets.h"

namespace viki {

namespace {

// The four object types of the clearance matrix, in the order the grid shows
// them (the vocabulary of pcb/ClearanceMatrix.h, not a new one).
const pcb::ClearanceObject kTypes[4] = {pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track,
                                        pcb::ClearanceObject::Via, pcb::ClearanceObject::Fill};

QString mmText(double mm) { return QStringLiteral("%1").arg(mm, 0, 'f', 3); }

QTableWidget* makeTable(QWidget* parent, const QString& name, const QStringList& headers)
{
    auto* t = new QTableWidget(parent);
    t->setObjectName(name);
    t->setColumnCount(int(headers.size()));
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    return t;
}

} // namespace

BoardSetupPanel::BoardSetupPanel(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("boardSetupPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    // The counters, verbatim the numbers `PCBRULES` prints. This label is the
    // screenshot's proof line; `boardSetup state` over IPC returns the same
    // numbers as JSON so a harness can compare them to the command line.
    m_header = new QLabel(this);
    m_header->setObjectName(QStringLiteral("boardSetupHeader"));
    m_header->setWordWrap(true);
    m_header->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_header);

    m_tabs = new QTabWidget(this);
    m_tabs->setObjectName(QStringLiteral("boardSetupTabs"));
    layout->addWidget(m_tabs, 1);

    // ---- 1. the stack
    m_stackTable = makeTable(this, QStringLiteral("boardSetupStackTable"),
                             {QStringLiteral("#"), QStringLiteral("Layer"),
                              QStringLiteral("Role"), QStringLiteral("Current")});
    m_tabs->addTab(m_stackTable, QStringLiteral("Stack"));

    // ---- 2. net classes + their members
    auto* classPage = new QWidget(this);
    auto* classLayout = new QVBoxLayout(classPage);
    classLayout->setContentsMargins(0, 0, 0, 0);
    m_classTable = makeTable(classPage, QStringLiteral("boardSetupClassTable"),
                             {QStringLiteral("Class"), QStringLiteral("Family"),
                              QStringLiteral("Tag"), QStringLiteral("Members")});
    classLayout->addWidget(m_classTable, 1);
    auto* memberRow = new QHBoxLayout();
    auto* addMemberBtn = new QPushButton(QStringLiteral("Add member…"), classPage);
    addMemberBtn->setObjectName(QStringLiteral("boardSetupAddMember"));
    auto* removeMemberBtn = new QPushButton(QStringLiteral("Remove member…"), classPage);
    removeMemberBtn->setObjectName(QStringLiteral("boardSetupRemoveMember"));
    memberRow->addWidget(addMemberBtn);
    memberRow->addWidget(removeMemberBtn);
    memberRow->addStretch(1);
    classLayout->addLayout(memberRow);
    m_memberList = new QListWidget(classPage);
    m_memberList->setObjectName(QStringLiteral("boardSetupMemberList"));
    classLayout->addWidget(m_memberList, 1);
    m_tabs->addTab(classPage, QStringLiteral("Net classes"));

    // ---- 3. rule sets (priority editable) + the rules of the selected set
    auto* setPage = new QWidget(this);
    auto* setLayout = new QVBoxLayout(setPage);
    setLayout->setContentsMargins(0, 0, 0, 0);
    m_setTable = makeTable(setPage, QStringLiteral("boardSetupSetTable"),
                           {QStringLiteral("Set"), QStringLiteral("Priority"),
                            QStringLiteral("State"), QStringLiteral("Rules")});
    // Priority is the one column the user types in: 1 = highest, and the
    // resolution says so (pcb/RuleSets.h).
    m_setTable->setEditTriggers(QAbstractItemView::DoubleClicked
                                | QAbstractItemView::EditKeyPressed);
    setLayout->addWidget(m_setTable, 1);
    m_ruleTable = makeTable(setPage, QStringLiteral("boardSetupRuleTable"),
                            {QStringLiteral("Kind"), QStringLiteral("Rule"),
                             QStringLiteral("Priority"), QStringLiteral("On"),
                             QStringLiteral("Values")});
    setLayout->addWidget(m_ruleTable, 2);
    auto* ruleHint = new QLabel(
        QStringLiteral("Double-click a rule to edit one of its values — the gesture "
                       "is one transaction, undone by one UNDO."),
        setPage);
    ruleHint->setObjectName(QStringLiteral("boardSetupRuleHint"));
    ruleHint->setWordWrap(true);
    setLayout->addWidget(ruleHint);
    m_tabs->addTab(setPage, QStringLiteral("Rule sets"));

    // ---- 4. the clearance matrix, edited in place
    auto* matrixPage = new QWidget(this);
    auto* matrixLayout = new QVBoxLayout(matrixPage);
    matrixLayout->setContentsMargins(0, 0, 0, 0);
    m_matrixTable = makeTable(matrixPage, QStringLiteral("boardSetupMatrixTable"),
                              {QStringLiteral(""), QStringLiteral("pad"), QStringLiteral("track"),
                               QStringLiteral("via"), QStringLiteral("fill")});
    m_matrixTable->setEditTriggers(QAbstractItemView::DoubleClicked
                                   | QAbstractItemView::EditKeyPressed);
    // The grid IS the matrix: one entry per pair of object types. An empty cell
    // means the matrix does not name that pair (no distance is invented).
    m_matrixTable->verticalHeader()->setVisible(true);
    for (int r = 0; r < 4; ++r)
        m_matrixTable->setVerticalHeaderItem(
            r, new QTableWidgetItem(pcb::clearanceObjectName(kTypes[r])));
    matrixLayout->addWidget(m_matrixTable, 1);
    auto* matrixHint = new QLabel(
        QStringLiteral("One distance in millimetres per PAIR of object types · empty = the "
                       "matrix names no entry (nothing is assumed) · a pair with a "
                       "layer-restricted entry shows \"layer\" and is edited with "
                       "PCBCLEARANCE SET … LAYER; the DRC consults this matrix LAST."),
        matrixPage);
    matrixHint->setWordWrap(true);
    matrixLayout->addWidget(matrixHint);
    m_tabs->addTab(matrixPage, QStringLiteral("Clearance"));

    // ---- 5. the schematic's own directives, in another ink
    m_schTable = makeTable(this, QStringLiteral("boardSetupSchTable"),
                           {QStringLiteral("Kind"), QStringLiteral("Target"),
                            QStringLiteral("Value"), QStringLiteral("Entity")});
    m_schTable->setStyleSheet(QStringLiteral("QTableWidget { font-style: italic; }"));
    m_tabs->addTab(m_schTable, QStringLiteral("From schema"));

    connect(m_classTable, &QTableWidget::itemSelectionChanged, this, [this] {
        if (!m_refreshing)
            refreshClasses(); // show the MEMBERS of the class now selected
    });
    connect(m_setTable, &QTableWidget::itemSelectionChanged, this, [this] {
        if (!m_refreshing)
            refreshRules();
    });
    connect(m_setTable, &QTableWidget::cellChanged, this, &BoardSetupPanel::setCellChanged);
    connect(m_matrixTable, &QTableWidget::cellChanged, this,
            &BoardSetupPanel::matrixCellChanged);
    connect(m_ruleTable, &QTableWidget::cellDoubleClicked, this,
            &BoardSetupPanel::ruleCellChanged);
    connect(m_ruleTable, &QTableWidget::customContextMenuRequested, this,
            &BoardSetupPanel::ruleContextMenu);
    connect(m_classTable, &QTableWidget::customContextMenuRequested, this,
            &BoardSetupPanel::classContextMenu);
    connect(m_matrixTable, &QTableWidget::customContextMenuRequested, this,
            &BoardSetupPanel::matrixContextMenu);
    m_classTable->setContextMenuPolicy(Qt::CustomContextMenu);
    m_ruleTable->setContextMenuPolicy(Qt::CustomContextMenu);
    m_matrixTable->setContextMenuPolicy(Qt::CustomContextMenu);

    connect(addMemberBtn, &QPushButton::clicked, this, [this] {
        const QString cls = selectedClassName();
        if (cls.isEmpty())
            return;
        bool ok = false;
        const QString member =
            QInputDialog::getText(this, QStringLiteral("Add a member"),
                                  QStringLiteral("Member of class '%1':").arg(cls),
                                  QLineEdit::Normal, QString(), &ok)
                .trimmed();
        if (ok && !member.isEmpty())
            addMember(cls, member);
    });
    connect(removeMemberBtn, &QPushButton::clicked, this, [this] {
        const QString cls = selectedClassName();
        if (cls.isEmpty() || !m_memberList->currentItem())
            return;
        removeMember(cls, m_memberList->currentItem()->text());
    });
}

void BoardSetupPanel::attach(Document* doc, CommandContext* ctx, CommandProcessor* processor)
{
    m_doc = doc;
    m_ctx = ctx;
    m_processor = processor;
    refresh();
}

QJsonObject BoardSetupPanel::stateJson() const
{
    QJsonObject out;
    out[QStringLiteral("ok")] = true;
    out[QStringLiteral("header")] = m_header ? m_header->text() : QString();
    out[QStringLiteral("rules")] = m_lib.ruleCount(true);
    out[QStringLiteral("rulesAll")] = m_lib.ruleCount(false);
    out[QStringLiteral("classes")] = m_classes.size();
    out[QStringLiteral("sets")] = m_lib.size();
    out[QStringLiteral("appliedSets")] = m_lib.appliedCount();
    out[QStringLiteral("matrixEntries")] = m_matrix.size();
    out[QStringLiteral("matrixHasDefault")] = m_matrix.hasDefault;
    out[QStringLiteral("designSha256")] = pcb::designHash(m_classes, m_lib, m_matrix);
    out[QStringLiteral("layers")] = m_stackTable ? m_stackTable->rowCount() : 0;
    out[QStringLiteral("schematicDirectives")] =
        m_doc ? int(pcb::harvestSchConstraints(*m_doc).size()) : 0;
    // The matrix as a grid of pairs, so a harness reads the same cells the user
    // sees: "" = the matrix names no entry for that pair.
    QJsonArray grid;
    for (int r = 0; r < 4; ++r) {
        QJsonArray rowValues;
        for (int c = 0; c < 4; ++c)
            rowValues.append(m_matrixTable && m_matrixTable->item(r, c)
                                 ? m_matrixTable->item(r, c)->text()
                                 : QString());
        grid.append(rowValues);
    }
    out[QStringLiteral("matrix")] = grid;
    QJsonArray members;
    if (m_memberList)
        for (int i = 0; i < m_memberList->count(); ++i)
            members.append(m_memberList->item(i)->text());
    out[QStringLiteral("selectedClassMembers")] = members;
    out[QStringLiteral("selectedClass")] = selectedClassName();
    out[QStringLiteral("selectedSet")] = selectedSetName();
    // The rules of the selected set, whole: a harness (and a reader of the JSON)
    // sees the same rows the "Rule sets" tab shows, with each parameter's raw
    // text and, when it is a length, its millimetres.
    QJsonArray ruleRows;
    if (const pcb::RuleSet* set = m_lib.byName(selectedSetName())) {
        for (const pcb::DesignRule& r : set->rules.rules) {
            QJsonArray params;
            for (const pcb::RuleParam& p : r.params)
                params.append(QJsonObject{{QStringLiteral("name"), p.name},
                                          {QStringLiteral("raw"), p.raw},
                                          {QStringLiteral("length"), p.isLength},
                                          {QStringLiteral("mm"), p.mm}});
            ruleRows.append(QJsonObject{{QStringLiteral("kind"), r.kind},
                                        {QStringLiteral("name"), r.name},
                                        {QStringLiteral("priority"), r.priority},
                                        {QStringLiteral("enabled"), r.enabled},
                                        {QStringLiteral("params"), params}});
        }
    }
    out[QStringLiteral("selectedSetRules")] = ruleRows;
    return out;
}

void BoardSetupPanel::showTab(int index)
{
    if (m_tabs && index >= 0 && index < m_tabs->count())
        m_tabs->setCurrentIndex(index);
}

// ---------------------------------------------------------------------- gestures

bool BoardSetupPanel::submit(const QString& line)
{
    if (!m_processor)
        return false;
    const CommandProcessor::Result r = m_processor->submit(line, /*strict=*/true);
    for (const QString& m : m_ctx->messages())
        emit feedback(m);
    m_ctx->clearMessages();
    if (r.ok)
        emit designChanged();
    refresh();
    return r.ok;
}

bool BoardSetupPanel::setRuleValue(const QString& set, const QString& rule, const QString& param,
                                   const QString& value)
{
    return submit(QStringLiteral("PCBRULE SET \"%1\" \"%2\" \"%3\" %4").arg(set, rule, param, value));
}

bool BoardSetupPanel::setRuleEnabled(const QString& set, const QString& rule, bool on)
{
    return submit(QStringLiteral("PCBRULE %1 \"%2\" \"%3\"")
                      .arg(on ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"), set, rule));
}

bool BoardSetupPanel::setSetPriority(const QString& set, int priority)
{
    return submit(QStringLiteral("RULESET APPLY \"%1\" PRIORITY %2").arg(set).arg(priority));
}

bool BoardSetupPanel::addMember(const QString& className, const QString& member)
{
    return submit(QStringLiteral("PCBCLASS ADD \"%1\" \"%2\"").arg(className, member));
}

bool BoardSetupPanel::removeMember(const QString& className, const QString& member)
{
    return submit(QStringLiteral("PCBCLASS REMOVE \"%1\" \"%2\"").arg(className, member));
}

bool BoardSetupPanel::setClearance(const QString& pair, double mm)
{
    return submit(QStringLiteral("PCBCLEARANCE SET %1 %2").arg(pair).arg(mm, 0, 'f', 4));
}

bool BoardSetupPanel::clearClearance(const QString& pair)
{
    return submit(QStringLiteral("PCBCLEARANCE CLEAR %1").arg(pair));
}

// ---------------------------------------------------------------------- refresh

void BoardSetupPanel::refresh()
{
    m_refreshing = true;
    m_classes = pcb::NetClassSet();
    m_lib = pcb::RuleLibrary();
    m_matrix = pcb::ClearanceMatrix();
    if (m_doc && m_doc->hasPcbDesign())
        pcb::pcbDesignFromJson(m_doc->pcbDesign(), m_classes, m_lib, m_matrix);
    const QString keepClass = selectedClassName();
    const QString keepSet = selectedSetName();
    refreshHeader();
    refreshStack();
    refreshClasses();
    refreshSets();
    refreshRules();
    refreshMatrix();
    refreshSchema();
    // Keep the selection where the user left it across a refresh.
    for (int r = 0; r < m_classTable->rowCount(); ++r)
        if (m_classTable->item(r, 0) && m_classTable->item(r, 0)->text() == keepClass)
            m_classTable->selectRow(r);
    for (int r = 0; r < m_setTable->rowCount(); ++r)
        if (m_setTable->item(r, 0) && m_setTable->item(r, 0)->text() == keepSet)
            m_setTable->selectRow(r);
    refreshClasses();
    refreshRules();
    m_refreshing = false;
}

void BoardSetupPanel::refreshHeader()
{
    if (!m_doc || !m_doc->hasPcbDesign()) {
        m_header->setText(QStringLiteral("board: no design model — open a .PcbDoc"));
        return;
    }
    m_header->setText(QStringLiteral(
                          "%1 rule(s) in force · %2 class(es) · %3 rule set(s) · "
                          "%4 clearance entr(ies) · %5 schematic directive(s) · design sha256 %6")
                          .arg(m_lib.ruleCount(true))
                          .arg(m_classes.size())
                          .arg(m_lib.size())
                          .arg(m_matrix.size())
                          .arg(m_doc ? pcb::harvestSchConstraints(*m_doc).size() : 0)
                          .arg(pcb::designHash(m_classes, m_lib, m_matrix).left(16)));
}

void BoardSetupPanel::refreshStack()
{
    m_stackTable->setRowCount(0);
    if (!m_doc)
        return;
    const std::vector<const Layer*> stack = m_doc->layersByPaintOrder();
    // Outermost first: the list reads like the board cross-section (E1).
    m_stackTable->setRowCount(int(stack.size()));
    int row = 0;
    for (auto it = stack.rbegin(); it != stack.rend(); ++it, ++row) {
        const Layer* l = *it;
        m_stackTable->setItem(row, 0, new QTableWidgetItem(QString::number(row + 1)));
        m_stackTable->setItem(row, 1, new QTableWidgetItem(l->name));
        m_stackTable->setItem(row, 2, new QTableWidgetItem(l->gerberRole));
        auto* cur = new QTableWidgetItem(l->id == m_doc->currentLayer() ? QStringLiteral("●")
                                                                       : QString());
        cur->setTextAlignment(Qt::AlignCenter);
        m_stackTable->setItem(row, 3, cur);
    }
    m_stackTable->resizeColumnsToContents();
    m_stackTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
}

void BoardSetupPanel::refreshClasses()
{
    const QString keep = selectedClassName();
    m_classTable->blockSignals(true);
    m_classTable->setRowCount(int(m_classes.size()));
    int row = 0;
    for (const pcb::NetClass& c : m_classes.classes) {
        m_classTable->setItem(row, 0, new QTableWidgetItem(c.name));
        m_classTable->setItem(row, 1, new QTableWidgetItem(pcb::classKindName(c.kind)));
        m_classTable->setItem(row, 2,
                              new QTableWidgetItem(c.superClass ? QStringLiteral("built-in")
                                                                : (c.autoGenerated
                                                                       ? QStringLiteral("auto")
                                                                       : QStringLiteral("user"))));
        m_classTable->setItem(row, 3,
                              new QTableWidgetItem(QString::number(c.members.size())));
        ++row;
    }
    m_classTable->blockSignals(false);
    m_classTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    // The member list is half the answer ("classes with their members"): with no
    // row selected it would read empty on a fresh board.
    if (m_classTable->rowCount() > 0 && m_classTable->selectionModel()->selectedRows().isEmpty())
        m_classTable->selectRow(0);

    // The member list follows the selected class.
    m_memberList->clear();
    const pcb::NetClass* c = keep.isEmpty() ? nullptr : m_classes.byName(keep);
    if (!c && !m_classTable->selectionModel()->selectedRows().isEmpty()) {
        const int r = m_classTable->selectionModel()->selectedRows().first().row();
        if (m_classTable->item(r, 0))
            c = m_classes.byName(m_classTable->item(r, 0)->text());
    }
    if (!c)
        return;
    for (const QString& m : c->members)
        m_memberList->addItem(m);
}

void BoardSetupPanel::refreshSets()
{
    m_setTable->blockSignals(true);
    m_setTable->setRowCount(int(m_lib.size()));
    int row = 0;
    for (const pcb::RuleSet& s : m_lib.sets) {
        m_setTable->setItem(row, 0, new QTableWidgetItem(s.name));
        m_setTable->setItem(row, 1, new QTableWidgetItem(QString::number(s.priority)));
        m_setTable->setItem(row, 2, new QTableWidgetItem(s.applied ? QStringLiteral("applied")
                                                                  : QStringLiteral("STAGED")));
        m_setTable->setItem(row, 3, new QTableWidgetItem(QString::number(s.rules.size())));
        ++row;
    }
    m_setTable->blockSignals(false);
    m_setTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
}

void BoardSetupPanel::refreshRules()
{
    m_ruleTable->setRowCount(0);
    const pcb::RuleSet* s = m_lib.byName(selectedSetName());
    if (!s)
        return;
    m_ruleTable->setRowCount(s->rules.size());
    int row = 0;
    for (const pcb::DesignRule& r : s->rules.rules) {
        m_ruleTable->setItem(row, 0, new QTableWidgetItem(r.kind));
        m_ruleTable->setItem(row, 1, new QTableWidgetItem(r.name));
        m_ruleTable->setItem(row, 2, new QTableWidgetItem(QString::number(r.priority)));
        m_ruleTable->setItem(row, 3, new QTableWidgetItem(r.enabled ? QStringLiteral("on")
                                                                    : QStringLiteral("off")));
        QStringList params;
        for (const pcb::RuleParam& p : r.params)
            params.append(QStringLiteral("%1=%2").arg(p.name, p.raw));
        m_ruleTable->setItem(row, 4, new QTableWidgetItem(params.join(QLatin1Char(' '))));
        ++row;
    }
    m_ruleTable->resizeColumnsToContents();
    m_ruleTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
}

void BoardSetupPanel::refreshMatrix()
{
    m_matrixTable->blockSignals(true);
    m_matrixTable->setRowCount(4);
    // The row labels are set HERE, not in the constructor: a vertical header item
    // only sticks once its row exists (measured — the grid read 1/2/3/4).
    m_matrixTable->verticalHeader()->setVisible(true);
    for (int r = 0; r < 4; ++r)
        m_matrixTable->setVerticalHeaderItem(
            r, new QTableWidgetItem(pcb::clearanceObjectName(kTypes[r])));
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            const pcb::ClearanceEntry* e = m_matrix.find(kTypes[r], kTypes[c], 0, QString());
            QString text;
            if (e)
                text = mmText(e->mm);
            else {
                // A layer-restricted entry for the same pair: name it, do not
                // edit it here (its key carries the layer).
                const QStringList described = m_matrix.describe();
                const QString pair = pcb::ClearanceEntry{kTypes[r], kTypes[c], 0.0, 0, QString()}.pair();
                for (const QString& line : described)
                    if (line.startsWith(pair + QLatin1Char(' '))
                        && !line.contains(QLatin1String("any layer")))
                        text = QStringLiteral("layer");
            }
            m_matrixTable->setItem(r, c, new QTableWidgetItem(text));
        }
    }
    if (m_matrix.hasDefault) {
        m_matrixTable->setToolTip(
            QStringLiteral("default for every pair not named: %1 mm").arg(mmText(m_matrix.defaultMm)));
    }
    m_matrixTable->blockSignals(false);
}

void BoardSetupPanel::refreshSchema()
{
    m_schTable->setRowCount(0);
    if (!m_doc)
        return;
    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(*m_doc);
    m_schTable->setRowCount(sch.size());
    int row = 0;
    for (const pcb::SchConstraint& c : sch.items) {
        m_schTable->setItem(row, 0, new QTableWidgetItem(c.kind));
        m_schTable->setItem(row, 1, new QTableWidgetItem(c.origin()));
        m_schTable->setItem(row, 2, new QTableWidgetItem(QStringLiteral("%1 mm").arg(c.mm, 0, 'f', 4)));
        m_schTable->setItem(row, 3, new QTableWidgetItem(QString::number(qint64(c.entity))));
        ++row;
    }
    m_schTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
}

// ------------------------------------------------------------------------ edits

void BoardSetupPanel::ruleCellChanged(int row, int column)
{
    if (m_refreshing || column != 4)
        return;
    const pcb::RuleSet* s = m_lib.byName(selectedSetName());
    if (!s || row < 0 || row >= int(s->rules.size()))
        return;
    const pcb::DesignRule& rule = s->rules.rules[size_t(row)];
    if (rule.params.empty())
        return;
    QStringList names;
    for (const pcb::RuleParam& p : rule.params)
        names.append(p.name);
    bool ok = false;
    const QString param =
        QInputDialog::getItem(this, QStringLiteral("Edit a rule value"),
                              QStringLiteral("Rule '%1' of set '%2' — parameter:")
                                  .arg(rule.name, s->name),
                              names, 0, false, &ok);
    if (!ok)
        return;
    const QString current = rule.raw(param);
    const QString value = QInputDialog::getText(this, QStringLiteral("New value"),
                                                QStringLiteral("%1 = (millimetres or a value with "
                                                               "mil/mm/in)").arg(param),
                                                QLineEdit::Normal, current, &ok);
    if (ok && !value.trimmed().isEmpty())
        setRuleValue(s->name, rule.name, param, value.trimmed());
}

void BoardSetupPanel::setCellChanged(int row, int column)
{
    if (m_refreshing || column != 1)
        return;
    QTableWidgetItem* nameItem = m_setTable->item(row, 0);
    QTableWidgetItem* prioItem = m_setTable->item(row, 1);
    if (!nameItem || !prioItem)
        return;
    bool ok = false;
    const int prio = prioItem->text().toInt(&ok);
    const pcb::RuleSet* s = m_lib.byName(nameItem->text());
    if (!ok || (s && s->priority == prio)) {
        setSetPriority(nameItem->text(), s ? s->priority : 1); // re-display the real value
        return;
    }
    if (!setSetPriority(nameItem->text(), prio))
        refresh();
}

void BoardSetupPanel::matrixCellChanged(int row, int column)
{
    if (m_refreshing || row < 0 || row > 3 || column < 0 || column > 3)
        return;
    const QString pair =
        pcb::ClearanceEntry{kTypes[row], kTypes[column], 0.0, 0, QString()}.pair();
    const QString text = m_matrixTable->item(row, column)
                             ? m_matrixTable->item(row, column)->text().trimmed()
                             : QString();
    if (text.isEmpty() || text.compare(QLatin1String("layer"), Qt::CaseInsensitive) == 0) {
        if (m_matrix.find(kTypes[row], kTypes[column], 0, QString()))
            clearClearance(pair);
        else
            refresh(); // "layer" and empty are both not editable in this grid
        return;
    }
    bool ok = false;
    const double mm = text.toDouble(&ok);
    if (!ok || mm <= 0.0) {
        refresh(); // a cell that is not a distance is not an edit
        return;
    }
    if (!setClearance(pair, mm))
        refresh();
}

void BoardSetupPanel::classContextMenu(const QPoint& pos)
{
    QTableWidgetItem* item = m_classTable->itemAt(pos);
    if (!item)
        return;
    const QString cls = m_classTable->item(item->row(), 0)->text();
    QMenu menu(this);
    QAction* add = menu.addAction(QStringLiteral("Add member…"));
    QAction* remove = menu.addAction(QStringLiteral("Remove member…"));
    QAction* chosen = menu.exec(m_classTable->viewport()->mapToGlobal(pos));
    if (!chosen)
        return;
    bool ok = false;
    if (chosen == add) {
        const QString m = QInputDialog::getText(this, QStringLiteral("Add a member"),
                                                QStringLiteral("Member of class '%1':").arg(cls),
                                                QLineEdit::Normal, QString(), &ok)
                              .trimmed();
        if (ok && !m.isEmpty())
            addMember(cls, m);
    } else if (chosen == remove) {
        const QString m = QInputDialog::getText(this, QStringLiteral("Remove a member"),
                                                QStringLiteral("Member to remove from '%1':").arg(cls),
                                                QLineEdit::Normal, QString(), &ok)
                              .trimmed();
        if (ok && !m.isEmpty())
            removeMember(cls, m);
    }
}

void BoardSetupPanel::ruleContextMenu(const QPoint& pos)
{
    QTableWidgetItem* item = m_ruleTable->itemAt(pos);
    if (!item)
        return;
    const pcb::RuleSet* s = m_lib.byName(selectedSetName());
    if (!s || item->row() < 0 || item->row() >= int(s->rules.size()))
        return;
    const pcb::DesignRule& rule = s->rules.rules[size_t(item->row())];
    QMenu menu(this);
    QAction* edit = menu.addAction(QStringLiteral("Edit a value…"));
    QAction* toggle = menu.addAction(rule.enabled ? QStringLiteral("Disable this rule")
                                                  : QStringLiteral("Enable this rule"));
    QAction* chosen = menu.exec(m_ruleTable->viewport()->mapToGlobal(pos));
    if (!chosen)
        return;
    if (chosen == edit)
        ruleCellChanged(item->row(), 4);
    else if (chosen == toggle)
        setRuleEnabled(s->name, rule.name, !rule.enabled);
}

void BoardSetupPanel::matrixContextMenu(const QPoint& pos)
{
    QTableWidgetItem* item = m_matrixTable->itemAt(pos);
    if (!item)
        return;
    const QString pair = pcb::ClearanceEntry{kTypes[item->row()], kTypes[item->column()], 0.0, 0,
                                             QString()}
                             .pair();
    QMenu menu(this);
    QAction* clear = menu.addAction(QStringLiteral("Remove the entry for %1").arg(pair));
    if (menu.exec(m_matrixTable->viewport()->mapToGlobal(pos)) == clear)
        clearClearance(pair);
}

QString BoardSetupPanel::selectedClassName() const
{
    const auto rows = m_classTable->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return QString();
    QTableWidgetItem* item = m_classTable->item(rows.first().row(), 0);
    return item ? item->text() : QString();
}

QString BoardSetupPanel::selectedSetName() const
{
    const auto rows = m_setTable->selectionModel()->selectedRows();
    if (!rows.isEmpty()) {
        QTableWidgetItem* item = m_setTable->item(rows.first().row(), 0);
        if (item)
            return item->text();
    }
    return m_lib.names().isEmpty() ? QString() : m_lib.names().first();
}

} // namespace viki
