#include "DrcPanel.h"

#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QTableWidget>
#include <QVBoxLayout>

#include "cmd/CommandContext.h"
#include "doc/Document.h"

namespace viki {
namespace {
// The dock is 505 px wide (the CAM column width the layer names need), so the
// columns are the ones a reader acts on: what failed, on which net, by which
// rule, by how much, and WHICH OBJECT — the ids are the point of the list.
enum Col { ColCheck = 0, ColNets, ColRule, ColMeasure, ColObjects, ColCount };
constexpr int kRoleIdA = Qt::UserRole;
constexpr int kRoleIdB = Qt::UserRole + 1;
} // namespace

DrcPanel::DrcPanel(QWidget* parent)
    : QWidget(parent)
{
    m_summary = new QLabel(QStringLiteral("Run PCBDRC to list the board's violations."), this);
    m_summary->setWordWrap(true);

    m_table = new QTableWidget(this);
    m_table->setColumnCount(ColCount);
    m_table->setHorizontalHeaderLabels({QStringLiteral("Check"), QStringLiteral("Nets"),
                                        QStringLiteral("Rule"),
                                        QStringLiteral("Measured / required"),
                                        QStringLiteral("Objects")});
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setSectionResizeMode(ColCheck, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColNets, QHeaderView::Interactive);
    m_table->setColumnWidth(ColNets, 120);
    m_table->horizontalHeader()->setSectionResizeMode(ColRule, QHeaderView::Interactive);
    m_table->setColumnWidth(ColRule, 90);
    m_table->horizontalHeader()->setSectionResizeMode(ColMeasure, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(ColObjects, QHeaderView::ResizeToContents);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addWidget(m_summary);
    layout->addWidget(m_table, 1);

    connect(m_table, &QTableWidget::cellDoubleClicked, this, &DrcPanel::onRowActivated);
}

void DrcPanel::attach(Document* doc, CommandContext* ctx)
{
    m_doc = doc;
    m_ctx = ctx;
    refresh();
}

void DrcPanel::refresh()
{
    if (!m_ctx) {
        return;
    }
    const pcb::DrcReport& rep = m_ctx->lastDrc();
    if (!m_ctx->hasDrc()) {
        m_table->setRowCount(0);
        m_rows = 0;
        m_summary->setText(QStringLiteral("Run PCBDRC to list the board's violations."));
        return;
    }
    m_summary->setText(
        QStringLiteral("%1 violation(s) · %2 width object(s) · %3 clearance pair(s) measured "
                       "· %4 · %5")
            .arg(rep.totalViolations())
            .arg(rep.widthObjects)
            .arg(rep.clearancePairs)
            .arg(m_ctx->lastDrcSource())
            .arg(rep.violationsNotListed > 0
                     ? QStringLiteral("%1 more not listed").arg(rep.violationsNotListed)
                     : QStringLiteral("all listed")));

    m_table->setRowCount(int(rep.violations.size()));
    for (int row = 0; row < int(rep.violations.size()); ++row) {
        const pcb::DrcViolation& v = rep.violations[size_t(row)];
        auto* check = new QTableWidgetItem(v.check);
        check->setData(kRoleIdA, qint64(v.idA));
        check->setData(kRoleIdB, qint64(v.idB));
        m_table->setItem(row, ColCheck, check);
        auto* nets = new QTableWidgetItem(v.netB.isEmpty()
                                              ? v.netA
                                              : QStringLiteral("%1 / %2").arg(v.netA, v.netB));
        // The pair of object types and the rule set are context, not columns: the
        // narrow dock keeps the ids visible instead.
        nets->setToolTip(QStringLiteral("%1%2%3")
                             .arg(v.pair.isEmpty() ? QString() : v.pair + QStringLiteral(" · "),
                                  v.ruleSet.isEmpty() ? QString() : v.ruleSet,
                                  v.detail.isEmpty() ? QString()
                                                     : QStringLiteral(" · ") + v.detail));
        m_table->setItem(row, ColNets, nets);
        m_table->setItem(row, ColRule,
                         new QTableWidgetItem(v.ruleSet.isEmpty()
                                                  ? (v.rule.isEmpty() ? QStringLiteral("matrix")
                                                                      : v.rule)
                                                  : QStringLiteral("%1 (%2)").arg(v.rule, v.ruleSet)));
        m_table->setItem(row, ColMeasure,
                         new QTableWidgetItem(QStringLiteral("%1 / %2 mm")
                                                  .arg(v.measured, 0, 'f', 3)
                                                  .arg(rep.violations[size_t(row)].upper
                                                           ? v.limit
                                                           : v.required,
                                                       0, 'f', 3)));
        // The ids, in the row, so the reader knows the click will land somewhere
        // named rather than "somewhere red".
        m_table->setItem(row, ColObjects,
                         new QTableWidgetItem(v.idB == kInvalidEntityId
                                                  ? QStringLiteral("id %1").arg(v.idA)
                                                  : QStringLiteral("id %1 · id %2")
                                                        .arg(v.idA)
                                                        .arg(v.idB)));
    }
    m_rows = int(rep.violations.size());
}

void DrcPanel::onRowActivated(int row, int)
{
    if (row < 0 || !m_table->item(row, ColCheck))
        return;
    const qint64 a = m_table->item(row, ColCheck)->data(kRoleIdA).toLongLong();
    const qint64 b = m_table->item(row, ColCheck)->data(kRoleIdB).toLongLong();
    if (a <= 0)
        return;
    emit violationActivated(a, b > 0 ? b : 0);
}

QJsonObject DrcPanel::stateJson() const
{
    QJsonArray rows;
    if (m_table) {
        for (int row = 0; row < m_rows; ++row) {
            const QTableWidgetItem* check = m_table->item(row, ColCheck);
            const QTableWidgetItem* nets = m_table->item(row, ColNets);
            const QTableWidgetItem* objects = m_table->item(row, ColObjects);
            rows.append(QJsonObject{
                {QStringLiteral("check"), check ? check->text() : QString()},
                {QStringLiteral("nets"), nets ? nets->text() : QString()},
                {QStringLiteral("objects"), objects ? objects->text() : QString()},
                {QStringLiteral("idA"), check ? check->data(kRoleIdA).toLongLong() : 0},
                {QStringLiteral("idB"), check ? check->data(kRoleIdB).toLongLong() : 0},
            });
        }
    }
    return QJsonObject{
        {QStringLiteral("ran"), m_ctx ? m_ctx->hasDrc() : false},
        {QStringLiteral("count"), m_ctx ? m_ctx->lastDrc().totalViolations() : 0},
        {QStringLiteral("rows"), m_rows},
        {QStringLiteral("source"), m_ctx ? m_ctx->lastDrcSource() : QString()},
        {QStringLiteral("violations"), rows},
    };
}

} // namespace viki
