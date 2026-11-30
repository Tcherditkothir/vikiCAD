#include "NetPanel.h"

#include <QHeaderView>
#include <QSignalBlocker>
#include <QLabel>
#include <QLineEdit>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

#include "cmd/CommandContext.h"
#include "pcb/NetIndex.h"

namespace viki {
namespace {

// The two facts a row carries beyond its text: what it is, and which id to give
// back when it is double-clicked.
enum RowKind { KindRoot = 0, KindNet = 1, KindComponent = 2, KindObject = 3 };
constexpr int kRoleKind = Qt::UserRole;      // RowKind
constexpr int kRoleKey = Qt::UserRole + 1;   // net name / designator / id

} // namespace

NetPanel::NetPanel(QWidget* parent)
    : QWidget(parent)
{
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(QStringLiteral("Filter nets and components…"));
    m_search->setClearButtonEnabled(true);

    m_tree = new QTreeWidget(this);
    m_tree->setColumnCount(2);
    m_tree->setHeaderLabels({QStringLiteral("Net / Component"), QStringLiteral("Contents")});
    m_tree->setRootIsDecorated(true);
    m_tree->setUniformRowHeights(true);
    m_tree->setAlternatingRowColors(true);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_tree->setColumnWidth(0, 210);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);

    m_status = new QLabel(this);
    m_status->setWordWrap(true);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addWidget(m_search);
    layout->addWidget(m_tree, 1);
    layout->addWidget(m_status);

    connect(m_search, &QLineEdit::textChanged, this, [this](const QString&) {
        applyFilter();
    });
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, &NetPanel::onItemActivated);
}

void NetPanel::attach(Document* doc, CommandContext* ctx)
{
    m_doc = doc;
    m_ctx = ctx;
    m_built = false;
    m_lastRevision = 0;
    refresh();
}

void NetPanel::refresh()
{
    if (!m_doc || !m_ctx)
        return;
    // THE LIVE HALF, in the window: asking the panel to redraw is what keeps the
    // index current. sync() is the delta path whenever the document can say what
    // it touched, so this is cheap enough to call on every interaction (measured
    // at 27 us for a three-segment route on S5M0PCBA1).
    pcb::NetIndex& index = m_ctx->netIndex();
    index.sync(*m_doc);
    const uint64_t revision = index.revision();
    if (m_built && revision == m_lastRevision && m_search->text() == m_lastFilter)
        return; // nothing moved and nothing was typed: do not touch the tree
    m_lastRevision = revision;
    rebuildTree();
}

void NetPanel::rebuildTree()
{
    pcb::NetIndex& index = m_ctx->netIndex();
    const QSignalBlocker block(m_tree);
    m_tree->clear();

    // --- the Nets half
    auto* netsRoot = new QTreeWidgetItem(m_tree);
    netsRoot->setText(0, QStringLiteral("Nets (%1)").arg(index.nets().size()));
    netsRoot->setData(0, kRoleKind, int(KindRoot));
    for (const pcb::NetIndexEntry& n : index.nets()) {
        auto* netItem = new QTreeWidgetItem(netsRoot);
        netItem->setText(0, n.name.isEmpty() ? QStringLiteral("(no net)") : n.name);
        netItem->setText(1, QStringLiteral("%1 obj · %2 pad")
                                .arg(n.objects.size())
                                .arg(n.pads));
        netItem->setData(0, kRoleKind, int(KindNet));
        netItem->setData(0, kRoleKey, n.name);
        if (n.name == m_selectedNet)
            netItem->setSelected(true);
        // The children are the OBJECTS: a pad by its own name, a copper object by
        // its role and layer, each with the id a cross-probe needs.
        for (const pcb::NetObjectRef& o : n.objects) {
            auto* row = new QTreeWidgetItem(netItem);
            if (o.role == QLatin1String("pad")) {
                row->setText(0, QStringLiteral("pad %1")
                                    .arg(o.component.isEmpty()
                                             ? o.pad
                                             : QStringLiteral("%1.%2").arg(o.component, o.pad)));
            } else {
                row->setText(0, QStringLiteral("%1%2")
                                    .arg(o.role,
                                         o.layer.isEmpty() ? QString()
                                                           : QLatin1Char(' ') + o.layer));
            }
            row->setText(1, QStringLiteral("id %1").arg(o.id));
            row->setData(0, kRoleKind, int(KindObject));
            row->setData(0, kRoleKey, qint64(o.id));
        }
    }

    // --- the Components half
    auto* compsRoot = new QTreeWidgetItem(m_tree);
    compsRoot->setText(0, QStringLiteral("Components (%1)").arg(index.components().size()));
    compsRoot->setData(0, kRoleKind, int(KindRoot));
    for (const pcb::ComponentIndexEntry& c : index.components()) {
        auto* compItem = new QTreeWidgetItem(compsRoot);
        compItem->setText(0, c.designator);
        compItem->setText(1, QStringLiteral("%1 pad · %2 net")
                                 .arg(c.pads.size())
                                 .arg(c.nets.size()));
        compItem->setData(0, kRoleKind, int(KindComponent));
        compItem->setData(0, kRoleKey, c.designator);
        for (const QString& net : c.nets) {
            auto* row = new QTreeWidgetItem(compItem);
            row->setText(0, net);
            row->setData(0, kRoleKind, int(KindNet));
            row->setData(0, kRoleKey, net);
        }
    }

    netsRoot->setExpanded(m_search->text().trimmed().isEmpty() ? false : true);
    compsRoot->setExpanded(false);
    m_built = true;
    applyFilter();
}

void NetPanel::applyFilter()
{
    const QString needle = m_search->text().trimmed();
    m_lastFilter = needle;
    int visible = 0;
    const auto matches = [&needle](const QString& text) {
        return needle.isEmpty() || text.contains(needle, Qt::CaseInsensitive);
    };
    for (int r = 0; r < m_tree->topLevelItemCount(); ++r) {
        QTreeWidgetItem* root = m_tree->topLevelItem(r);
        int shownChildren = 0;
        for (int i = 0; i < root->childCount(); ++i) {
            QTreeWidgetItem* item = root->child(i);
            bool any = matches(item->text(0));
            // A net matches through its members too: typing "R114" must find the
            // nets that pad belongs to, not only the component row.
            for (int j = 0; j < item->childCount() && !any; ++j)
                any = matches(item->child(j)->text(0));
            item->setHidden(!any);
            if (any) {
                ++shownChildren;
                ++visible;
                if (!needle.isEmpty())
                    item->setExpanded(true); // the answer is the members
            }
        }
        root->setHidden(shownChildren == 0 && !matches(root->text(0)));
        // A filter whose matches stay behind a collapsed root is a filter the
        // reader cannot see: open the half that holds them.
        if (!needle.isEmpty() && shownChildren > 0)
            root->setExpanded(true);
    }
    m_visibleRows = visible;

    if (!m_ctx)
        return;
    const pcb::NetIndex& index = m_ctx->netIndex();
    m_status->setText(
        QStringLiteral("%1 row(s) · %2 net(s) · %3 component(s)%4")
            .arg(visible)
            .arg(index.nets().size())
            .arg(index.components().size())
            .arg(index.lastUpdateRescan ? QStringLiteral(" · index rebuilt %1 ms")
                                              .arg(index.lastRebuildMicros / 1000.0, 0, 'f', 1)
                                        : QStringLiteral(" · index patched in %1 µs")
                                              .arg(index.lastUpdateMicros)));
}

void NetPanel::onItemActivated(QTreeWidgetItem* item, int)
{
    if (!item || m_following)
        return;
    switch (item->data(0, kRoleKind).toInt()) {
    case KindNet: {
        const QString net = item->data(0, kRoleKey).toString();
        m_selectedNet = net;
        emit netActivated(net);
        break;
    }
    case KindComponent:
        emit componentActivated(item->data(0, kRoleKey).toString());
        break;
    case KindObject:
        emit objectActivated(item->data(0, kRoleKey).toLongLong());
        break;
    default:
        item->setExpanded(!item->isExpanded());
        break;
    }
}

void NetPanel::setFilter(const QString& text)
{
    m_search->setText(text);
    applyFilter();
}

void NetPanel::expandNets(bool open)
{
    for (int r = 0; r < m_tree->topLevelItemCount(); ++r) {
        QTreeWidgetItem* root = m_tree->topLevelItem(r);
        const bool netsHalf = root->text(0).startsWith(QLatin1String("Nets"));
        if (!netsHalf)
            continue;
        root->setExpanded(open);
        if (open)
            for (int i = 0; i < root->childCount(); ++i)
                root->child(i)->setExpanded(true);
    }
}

void NetPanel::followSelection(const QString& net)
{
    if (net == m_selectedNet)
        return;
    m_selectedNet = net;
    if (!m_built)
        return;
    // Highlight only: following the board must never emit netActivated, or a
    // click in the canvas would loop back into the canvas.
    m_following = true;
    m_tree->clearSelection();
    for (int r = 0; r < m_tree->topLevelItemCount(); ++r) {
        QTreeWidgetItem* root = m_tree->topLevelItem(r);
        for (int i = 0; i < root->childCount(); ++i) {
            QTreeWidgetItem* item = root->child(i);
            if (item->data(0, kRoleKind).toInt() != int(KindNet))
                continue;
            if (item->data(0, kRoleKey).toString() != net)
                continue;
            item->setSelected(true);
            if (!net.isEmpty()) {
                m_tree->scrollToItem(item);
                item->parent()->setExpanded(true);
            }
        }
    }
    m_following = false;
}

QJsonObject NetPanel::stateJson() const
{
    int nets = 0, comps = 0;
    if (m_ctx) {
        nets = int(m_ctx->netIndex().nets().size());
        comps = int(m_ctx->netIndex().components().size());
    }
    QJsonObject live;
    if (m_ctx) {
        const pcb::NetIndex& index = m_ctx->netIndex();
        live = QJsonObject{
            {QStringLiteral("revision"), qint64(index.revision())},
            {QStringLiteral("lastMicros"), double(index.lastSyncMicros)},
            {QStringLiteral("updateMicros"), double(index.lastUpdateMicros)},
            {QStringLiteral("lastTouched"), index.lastUpdateTouched},
            {QStringLiteral("lastRescan"), index.lastUpdateRescan},
            {QStringLiteral("digest"), index.digest()},
        };
    }
    return QJsonObject{
        {QStringLiteral("selectedNet"), m_selectedNet},
        {QStringLiteral("filter"), m_search ? m_search->text() : QString()},
        {QStringLiteral("rows"), m_visibleRows},
        {QStringLiteral("nets"), nets},
        {QStringLiteral("components"), comps},
        {QStringLiteral("live"), live},
    };
}

} // namespace viki
