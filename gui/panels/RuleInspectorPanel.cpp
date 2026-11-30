#include "RuleInspectorPanel.h"

#include <QBrush>
#include <QColor>
#include <QFont>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

#include "cmd/CommandContext.h"
#include "pcb/Constraints.h"
#include "pcb/RuleSets.h"

namespace viki {

namespace {

enum Col { ColKind = 0, ColOrigin, ColRule, ColSet, ColRank, ColValue, ColVerdict, ColCount };

QColor originInk(const QPalette& palette, pcb::RuleOrigin o)
{
    // The three origins must be told apart at a glance: the board's rules in the
    // theme's ordinary ink, a rule that applies through a class in a cool tint, and
    // a schematic directive in a warm one — it is a different document that says it.
    // The tints are mid-tones on purpose: the panel is read on a dark theme and on
    // a light one, and a hard-coded dark grey was invisible on the dark one.
    switch (o) {
    case pcb::RuleOrigin::Schematic:
        return QColor(214, 150, 50);
    case pcb::RuleOrigin::NetClass:
        return QColor(90, 160, 230);
    case pcb::RuleOrigin::PcbRule:
        break;
    }
    return palette.color(QPalette::Text);
}

} // namespace

RuleInspectorPanel::RuleInspectorPanel(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("ruleInspectorPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(4);

    m_subject = new QLabel(this);
    m_subject->setObjectName(QStringLiteral("ruleInspectorSubject"));
    m_subject->setWordWrap(true);
    m_subject->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_subject);

    m_table = new QTableWidget(this);
    m_table->setObjectName(QStringLiteral("ruleInspectorTable"));
    m_table->setColumnCount(ColCount);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral("Kind"), QStringLiteral("Origin"), QStringLiteral("Rule / directive"),
         QStringLiteral("Set"), QStringLiteral("Rank"), QStringLiteral("Value"),
         QStringLiteral("Verdict")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    layout->addWidget(m_table, 1);

    m_summary = new QLabel(this);
    m_summary->setObjectName(QStringLiteral("ruleInspectorSummary"));
    m_summary->setWordWrap(true);
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_summary);
}

void RuleInspectorPanel::attach(Document* doc, CommandContext* ctx)
{
    m_doc = doc;
    m_ctx = ctx;
    refresh();
}

void RuleInspectorPanel::refresh()
{
    m_rows.clear();
    m_kinds.clear();
    if (!m_doc || !m_ctx) {
        rebuild();
        return;
    }

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    if (m_doc->hasPcbDesign())
        pcb::pcbDesignFromJson(m_doc->pcbDesign(), classes, lib);

    // A single selected object with a net IS a subject: the inspector follows the
    // mouse without a command, which is the whole point of "select an object".
    if (m_ctx->selection().size() == 1) {
        const EntityId id = m_ctx->selection().ids().front();
        if (const Entity* e = m_doc->entity(id)) {
            const QJsonObject& x = e->extra();
            const QString net = x.value(QStringLiteral("pcb.net")).toString();
            if (!net.isEmpty()) {
                pcb::RuleInspection s;
                s.active = true;
                s.net = net;
                s.component = x.value(QStringLiteral("pcb.comp")).toString();
                s.pad = x.value(QStringLiteral("pcb.pad")).toString();
                s.isPad = x.value(QStringLiteral("pcb.role")).toString() == QLatin1String("pad");
                const int layer = x.value(QStringLiteral("pcb.layer")).toInt();
                s.layer = layer == 74 ? 0 : layer;
                s.source = QStringLiteral("canvas selection");
                m_ctx->ruleInspection() = s;
            }
        }
    }

    const pcb::RuleInspection& subject = m_ctx->ruleInspection();
    if (subject.active) {
        const pcb::ScopeSubject a = subject.subjectFor(classes);
        const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(*m_doc);
        m_kinds = pcb::inspectorKinds(a.isPad);
        m_rows = pcb::effectiveRuleRows(classes, lib, sch, a, pcb::ScopeSubject());
        m_subject->setText(QStringLiteral("%1  [%2]")
                               .arg(subject.describe(classes), subject.source));
    } else {
        m_subject->setText(subject.describe(classes));
    }
    rebuild();
}

void RuleInspectorPanel::rebuild()
{
    m_table->setRowCount(int(m_rows.size()));
    int row = 0;
    for (const pcb::EffectiveRuleRow& r : m_rows) {
        auto* kind = new QTableWidgetItem(r.kind);
        auto* origin = new QTableWidgetItem(pcb::ruleOriginName(r.origin));
        auto* name = new QTableWidgetItem(r.origin == pcb::RuleOrigin::Schematic
                                              ? QStringLiteral("schematic: %1").arg(r.scope)
                                              : r.name);
        auto* set = new QTableWidgetItem(r.set);
        auto* rank = new QTableWidgetItem(QString::number(r.rank));
        auto* value = new QTableWidgetItem(r.value);
        QString verdict;
        if (r.winner)
            verdict = QStringLiteral("◀ wins");
        else if (r.conflict)
            verdict = QStringLiteral("CONFLICT");
        else if (!r.eligible)
            verdict = QStringLiteral("not considered");
        else
            verdict = QStringLiteral("outranked");
        if (!r.note.isEmpty())
            verdict += QStringLiteral(" — %1").arg(r.note);
        auto* verdictItem = new QTableWidgetItem(verdict);

        const QColor ink = originInk(m_table->palette(), r.origin);
        for (QTableWidgetItem* item : {kind, origin, name, set, rank, value, verdictItem})
            item->setForeground(ink);
        // The winner is bold AND says so: a coloured row alone is not an answer.
        QFont f = m_table->font();
        f.setBold(r.winner);
        for (QTableWidgetItem* item : {kind, origin, name, set, rank, value, verdictItem})
            item->setFont(f);
        if (r.conflict) {
            // A conflict is red INK and the word CONFLICT, on whatever theme the
            // reader uses: a background tint that reads on a light theme is a black
            // hole on a dark one.
            const QColor red(240, 110, 110);
            for (QTableWidgetItem* item : {kind, origin, name, set, rank, value, verdictItem})
                item->setForeground(red);
        }
        m_table->setItem(row, ColKind, kind);
        m_table->setItem(row, ColOrigin, origin);
        m_table->setItem(row, ColRule, name);
        m_table->setItem(row, ColSet, set);
        m_table->setItem(row, ColRank, rank);
        m_table->setItem(row, ColValue, value);
        m_table->setItem(row, ColVerdict, verdictItem);
        ++row;
    }
    m_table->resizeColumnsToContents();
    m_table->horizontalHeader()->setSectionResizeMode(ColVerdict, QHeaderView::Stretch);

    QStringList lines;
    for (const QString& kind : m_kinds)
        lines.append(pcb::effectiveRowSummary(m_rows, kind));
    if (lines.isEmpty() && m_rows.empty())
        lines.append(QStringLiteral("No subject: select an object on the board, or type "
                                    "PCBRULE INSPECT NET <net>."));
    m_summary->setText(lines.join(QLatin1Char('\n')));
}

QJsonObject RuleInspectorPanel::stateJson() const
{
    QJsonObject out;
    out[QStringLiteral("ok")] = true;
    out[QStringLiteral("subject")] = m_subject ? m_subject->text() : QString();
    out[QStringLiteral("rows")] = int(m_rows.size());
    out[QStringLiteral("summary")] = m_summary ? m_summary->text() : QString();
    QJsonArray kindsSummaries;
    for (const QString& kind : m_kinds)
        kindsSummaries.append(pcb::effectiveRowSummary(m_rows, kind));
    out[QStringLiteral("perKind")] = kindsSummaries;
    QJsonArray winners;
    QJsonArray conflicts;
    QJsonArray rowsJson;
    for (const pcb::EffectiveRuleRow& r : m_rows) {
        if (r.winner)
            winners.append(QStringLiteral("%1:%2:%3").arg(r.kind, r.name, r.set));
        if (r.conflict)
            conflicts.append(QStringLiteral("%1:%2").arg(r.kind, r.name));
        rowsJson.append(QJsonObject{{QStringLiteral("kind"), r.kind},
                                    {QStringLiteral("origin"), pcb::ruleOriginName(r.origin)},
                                    {QStringLiteral("name"), r.name},
                                    {QStringLiteral("set"), r.set},
                                    {QStringLiteral("rank"), r.rank},
                                    {QStringLiteral("value"), r.value},
                                    {QStringLiteral("eligible"), r.eligible},
                                    {QStringLiteral("winner"), r.winner},
                                    {QStringLiteral("conflict"), r.conflict},
                                    {QStringLiteral("note"), r.note}});
    }
    out[QStringLiteral("winners")] = winners;
    out[QStringLiteral("conflicts")] = conflicts;
    out[QStringLiteral("table")] = rowsJson;
    return out;
}

} // namespace viki
