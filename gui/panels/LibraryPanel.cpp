#include "LibraryPanel.h"

#include <QDrag>
#include <QMimeData>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <algorithm>

#include "io/ClipboardIo.h"
#include "pcb/CrossSelect.h"

namespace viki {
namespace {

constexpr int kRoleKind = LibraryTreeWidget::kRoleKind;
constexpr int kRoleName = LibraryTreeWidget::kRoleName;

QMimeData* libraryMimeData(const QList<QTreeWidgetItem*>& items, QString* record)
{
    // Only a SYMBOL or FOOTPRINT row is placeable; a root or 3D-model row is
    // refused (no payload, so no drop is accepted downstream). One row per
    // drag, the one the hand grabbed.
    auto* mime = new QMimeData;
    if (record)
        record->clear();
    for (QTreeWidgetItem* item : items) {
        const QString kind = item->data(0, kRoleKind).toString();
        if (kind != QStringLiteral("symbol") && kind != QStringLiteral("footprint"))
            continue;
        const QByteArray payload = (kind + QLatin1Char('\n') +
                                    item->data(0, kRoleName).toString()).toUtf8();
        mime->setData(QLatin1String(kLibraryMimeType), payload);
        if (record)
            *record = QString::fromUtf8(payload);
        break;
    }
    return mime;
}

QString shortText(const QString& s, int max = 120)
{
    return s.size() > max ? s.left(max - 1) + QStringLiteral("…") : s;
}

} // namespace

QMimeData* LibraryTreeWidget::dragMimeData(const QList<QTreeWidgetItem*>& items) const
{
    return libraryMimeData(items, &lastPayload);
}

QMimeData* LibraryTreeWidget::mimeData(const QList<QTreeWidgetItem*>& items) const
{
    return dragMimeData(items);
}


LibraryPanel::LibraryPanel(QWidget* parent)
    : QWidget(parent)
{
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(QStringLiteral("Filter symbols, footprints, models…"));
    m_search->setClearButtonEnabled(true);
    m_search->setObjectName(QStringLiteral("librarySearch"));

    m_tree = new LibraryTreeWidget(this);
    m_tree->setObjectName(QStringLiteral("libraryTree"));
    // LIB-14 — a press on a symbol/footprint row followed by a movement IS a
    // drag. QAbstractItemView runs the gesture and calls our mimeData(); only
    // rows carrying `kRoleKind` are draggable, model/root rows are not.
    m_tree->setDragEnabled(true);
    m_tree->setDragDropMode(QAbstractItemView::DragOnly);
    m_tree->setDefaultDropAction(Qt::CopyAction);
    m_tree->setColumnCount(2);
    m_tree->setHeaderLabels({QStringLiteral("Library entry"), QStringLiteral("Details")});
    m_tree->setRootIsDecorated(true);
    m_tree->setUniformRowHeights(true);
    m_tree->setAlternatingRowColors(true);
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_tree->setColumnWidth(0, 220);
    m_tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);

    m_trio = new QLabel(this);
    m_trio->setObjectName(QStringLiteral("libraryTrio"));
    m_trio->setWordWrap(true);
    m_trio->setTextInteractionFlags(Qt::TextSelectableByMouse);

    m_target = new QLabel(this);
    m_target->setObjectName(QStringLiteral("libraryTarget"));
    m_target->setWordWrap(true);

    m_place = new QPushButton(QStringLiteral("Placer"), this);
    m_place->setObjectName(QStringLiteral("libraryPlace"));
    m_check = new QPushButton(QStringLiteral("FOOTCHECK"), this);
    m_check->setObjectName(QStringLiteral("libraryFootcheck"));

    auto* buttons = new QHBoxLayout;
    buttons->addWidget(m_place, 1);
    buttons->addWidget(m_check);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addWidget(m_search);
    layout->addWidget(m_tree, 1);
    layout->addWidget(m_trio);
    layout->addWidget(m_target);
    layout->addLayout(buttons);

    connect(m_search, &QLineEdit::textChanged, this, &LibraryPanel::onFilterChanged);
    connect(m_tree, &QTreeWidget::itemSelectionChanged, this,
            &LibraryPanel::onItemSelectionChanged);
    connect(m_place, &QPushButton::clicked, this, &LibraryPanel::onPlace);
    connect(m_check, &QPushButton::clicked, this, &LibraryPanel::onFootcheck);
}

LibraryPanel::~LibraryPanel() = default;

void LibraryPanel::attach(Document* doc)
{
    m_doc = doc;
    refresh();
}

void LibraryPanel::refresh()
{
    // A library is a file-backed store: rescanning is the only way to see a
    // change made by IMPORTLIB outside this window. The panel is small (7 rows
    // shipped) so a full scan costs nothing.
    m_model = io::scanLibraryIndex();
    rebuildTree();
    updateTrioPanel();
}

void LibraryPanel::rebuildTree()
{
    const QSignalBlocker block(m_tree);
    const QString previous = m_selectedName;
    m_rebuilding = true;
    m_tree->clear();

    QTreeWidgetItem* symbolRoot = new QTreeWidgetItem(m_tree);
    symbolRoot->setText(0, QStringLiteral("Symbols (%1)").arg(m_model.symbols.size()));
    symbolRoot->setData(0, kRoleKind, QStringLiteral("root"));
    for (const io::LibraryRow& r : m_model.symbols) {
        auto* item = new QTreeWidgetItem(symbolRoot);
        item->setText(0, r.name);
        item->setText(1, QStringLiteral("%1 · %2").arg(r.prefix, QString::number(r.pins)));
        item->setData(0, kRoleKind, QStringLiteral("symbol"));
        item->setData(0, kRoleName, r.name);
        item->setToolTip(0, shortText(r.description));
    }

    QTreeWidgetItem* fpRoot = new QTreeWidgetItem(m_tree);
    fpRoot->setText(0, QStringLiteral("Footprints (%1)").arg(m_model.footprints.size()));
    fpRoot->setData(0, kRoleKind, QStringLiteral("root"));
    for (const io::LibraryRow& r : m_model.footprints) {
        auto* item = new QTreeWidgetItem(fpRoot);
        item->setText(0, r.name);
        item->setText(1, QStringLiteral("%1 pad · %2 mm").arg(r.pads).arg(r.heightMm, 0, 'f', 2));
        item->setData(0, kRoleKind, QStringLiteral("footprint"));
        item->setData(0, kRoleName, r.name);
        item->setToolTip(0, shortText(r.description));
    }

    QTreeWidgetItem* modelRoot = new QTreeWidgetItem(m_tree);
    modelRoot->setText(0, QStringLiteral("3D models (%1)").arg(m_model.footprints.size()));
    modelRoot->setData(0, kRoleKind, QStringLiteral("root"));
    for (const io::LibraryRow& r : m_model.footprints) {
        if (r.model3d.isEmpty())
            continue;
        auto* item = new QTreeWidgetItem(modelRoot);
        item->setText(0, r.model3d);
        item->setText(1, r.modelPresent ? QStringLiteral("file present")
                                        : QStringLiteral("file missing"));
        item->setData(0, kRoleKind, QStringLiteral("model3d"));
        item->setData(0, kRoleName, r.model3d);
    }

    symbolRoot->setExpanded(true);
    fpRoot->setExpanded(true);
    modelRoot->setExpanded(false);
    m_rebuilding = false;
    onFilterChanged(m_search->text());
    if (!previous.isEmpty())
        select(m_selectedKind, previous);
}

void LibraryPanel::setFilter(const QString& text)
{
    m_search->setText(text);
    onFilterChanged(text);
}

void LibraryPanel::onFilterChanged(const QString& text)
{
    const QString needle = text.trimmed().toLower();
    int visible = 0;
    for (int r = 0; r < m_tree->topLevelItemCount(); ++r) {
        QTreeWidgetItem* root = m_tree->topLevelItem(r);
        int shown = 0;
        for (int i = 0; i < root->childCount(); ++i) {
            QTreeWidgetItem* item = root->child(i);
            const bool match = needle.isEmpty() || item->text(0).toLower().contains(needle)
                               || item->text(1).toLower().contains(needle);
            item->setHidden(!match);
            if (match) {
                ++shown;
                ++visible;
            }
        }
        root->setHidden(shown == 0);
        if (!needle.isEmpty() && shown > 0)
            root->setExpanded(true);
    }
    // The filter is a search of the library, not of the document: a row hidden
    // by it is not deleted. The status line says how many rows survived.
    m_target->setText(QStringLiteral("%1 entrée(s) visible(s) · %2 symboles · %3 empreintes")
                          .arg(visible)
                          .arg(m_model.symbols.size())
                          .arg(m_model.footprints.size()));
    updateTrioPanel();
}

void LibraryPanel::onItemSelectionChanged()
{
    if (m_rebuilding)
        return;
    const QList<QTreeWidgetItem*> sel = m_tree->selectedItems();
    if (sel.isEmpty())
        return;
    QTreeWidgetItem* item = sel.first();
    const QString kind = item->data(0, kRoleKind).toString();
    if (kind == QStringLiteral("root"))
        return;
    updateSelection(kind, item->data(0, kRoleName).toString());
}

const io::LibraryRow* LibraryPanel::selectedRow() const
{
    if (m_selectedKind == QStringLiteral("symbol")) {
        for (const io::LibraryRow& r : m_model.symbols)
            if (r.name == m_selectedName)
                return &r;
    } else {
        for (const io::LibraryRow& r : m_model.footprints)
            if (r.name == m_selectedName)
                return &r;
    }
    return nullptr;
}

void LibraryPanel::updateSelection(const QString& kindName, const QString& name)
{
    if (m_selectedKind == kindName && m_selectedName == name)
        return;
    m_selectedKind = kindName;
    m_selectedName = name;
    updateTrioPanel();
}

bool LibraryPanel::select(const QString& kindName, const QString& name)
{
    QTreeWidgetItem* found = nullptr;
    for (int r = 0; r < m_tree->topLevelItemCount() && !found; ++r) {
        QTreeWidgetItem* root = m_tree->topLevelItem(r);
        for (int i = 0; i < root->childCount(); ++i) {
            QTreeWidgetItem* item = root->child(i);
            if (item->data(0, kRoleKind).toString() == kindName
                && item->data(0, kRoleName).toString() == name) {
                found = item;
                break;
            }
        }
    }
    if (!found)
        return false;
    const QSignalBlocker block(m_tree);
    m_tree->clearSelection();
    found->setSelected(true);
    m_tree->scrollToItem(found);
    found->parent()->setExpanded(true);
    updateSelection(kindName, name);
    return true;
}

void LibraryPanel::expandAll(bool open)
{
    for (int r = 0; r < m_tree->topLevelItemCount(); ++r)
        m_tree->topLevelItem(r)->setExpanded(open);
}

void LibraryPanel::updateTrioPanel()
{
    const io::Trio t = m_model.trio(m_selectedKind, m_selectedName);
    QStringList lines;
    if (m_selectedName.isEmpty()) {
        lines << QStringLiteral("Sélectionnez une entrée pour voir son trio.");
    } else {
        for (const io::TrioLeg& l : t.legs) {
            lines << QStringLiteral("%1  %2  %3%4")
                         .arg(io::libraryKindName(l.kind), l.name,
                              l.present ? QStringLiteral("✓") : QStringLiteral("✗"),
                              l.detail.isEmpty() ? QString() : QStringLiteral(" — %1").arg(l.detail));
        }
        if (!t.missing.isEmpty())
            lines << QStringLiteral("Manquant : %1").arg(t.missing.join(QStringLiteral(" · ")));
    }
    m_trio->setText(lines.join(QLatin1Char('\n')));

    const io::LibraryRow* row = selectedRow();
    QString reason;
    const bool placeable = row ? placeableHere(*row, &reason) : false;
    const QString side = m_doc ? QLatin1String(pcb::sideName(pcb::sideOf(*m_doc)))
                               : QStringLiteral("none");
    m_target->setText(QStringLiteral("%1 entrée(s) visible(s) · %2 symboles · %3 empreintes\n"
                                     "Document courant : %4 · %5")
                          .arg(QString::number(m_model.filtered(m_search->text()).size()),
                               QString::number(m_model.symbols.size()),
                               QString::number(m_model.footprints.size()), side,
                               row ? (placeable ? QStringLiteral("Placer disponible")
                                                : reason)
                                   : QStringLiteral("aucune sélection")));
    m_place->setEnabled(placeable);
    m_check->setEnabled(row && row->kind == io::LibraryKind::Footprint);
}

bool LibraryPanel::placeableHere(const io::LibraryRow& row, QString* reason) const
{
    if (!m_doc) {
        if (reason)
            *reason = QStringLiteral("aucun document ouvert");
        return false;
    }
    const pcb::DocSide side = pcb::sideOf(*m_doc);
    const bool symbol = row.kind == io::LibraryKind::Symbol;
    const bool ok = symbol ? side == pcb::DocSide::Sheet : side == pcb::DocSide::Board;
    if (!ok && reason)
        *reason = symbol ? QStringLiteral("Placer un symbole demande une feuille active")
                         : QStringLiteral("Placer une empreinte demande une planche active");
    return ok;
}

void LibraryPanel::onPlace()
{
    const io::LibraryRow* row = selectedRow();
    if (!row)
        return;
    QString reason;
    if (!placeableHere(*row, &reason)) {
        emit feedback(reason);
        return;
    }
    emit placeRequested(io::libraryKindName(row->kind), row->name);
}

void LibraryPanel::onFootcheck()
{
    const io::LibraryRow* row = selectedRow();
    if (!row || row->kind != io::LibraryKind::Footprint)
        return;
    emit placeRequested(QStringLiteral("footcheck"), row->name);
}

QJsonObject LibraryPanel::stateJson() const
{
    QJsonObject out = m_model.stateJson(m_search->text(), m_selectedKind, m_selectedName);
    out.insert(QStringLiteral("placeable"), m_place->isEnabled());
    out.insert(QStringLiteral("target"),
               m_doc ? QString(QLatin1String(pcb::sideName(pcb::sideOf(*m_doc))))
                     : QStringLiteral("none"));
    // LIB-14 — what the last drag out of this panel actually carried, so a
    // headless proof can name the payload without scraping a screenshot.
    out.insert(QStringLiteral("lastDrag"), m_tree ? m_tree->lastPayload : QString());
    return out;
}

} // namespace viki
