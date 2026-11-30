#include "LayerPanel.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "canvas/CanvasWidget.h"
#include "doc/GerberRole.h"
#include "pcb/ObjectTypes.h"

namespace viki {

namespace {
enum Col {
    ColCurrent = 0,
    ColName,
    ColColor,
    ColVisible,
    ColLocked,
    ColAlpha,
    ColRank,
    ColRole,
    ColCount
};
}

LayerPanel::LayerPanel(QWidget* parent)
    : QWidget(parent)
{
    m_table = new QTableWidget(this);
    m_table->setColumnCount(ColCount);
    m_table->setHorizontalHeaderLabels(
        {QStringLiteral(""), QStringLiteral("Name"), QStringLiteral("Color"),
         QStringLiteral("On"), QStringLiteral("Lock"), QStringLiteral("Alpha"),
         QStringLiteral("Rank"), QStringLiteral("Role")});
    m_table->horizontalHeader()->setSectionResizeMode(ColName, QHeaderView::Interactive);
    // The name is the only column that needs room; a board's rows are read as
    // "which layer is this", and "PCB_Overlay_Bottom" elided to
    // "PCB_Overlay_..." is the one thing that makes the panel useless. 150 px
    // holds the longest reader name; the dock is widened to match
    // (MainWindow::resizeDocks).
    m_table->setColumnWidth(ColName, 145);
    m_table->horizontalHeader()->setSectionResizeMode(ColColor, QHeaderView::Fixed);
    m_table->setColumnWidth(ColColor, 54);
    for (const int col : {ColCurrent, ColVisible, ColLocked, ColAlpha, ColRank, ColRole}) {
        m_table->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    }
    m_table->verticalHeader()->setVisible(false);
    // Multi-select: "On"/"Lock" then apply to the whole selected group (a
    // board has 10..32 layers, and "hide every bottom side layer" is one
    // gesture, not ten).
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    // Click a header to sort (by name, color, On/Lock state, alpha, rank).
    // Row->layer lookups go through the item's stored id, so sorting is safe.
    // Default order = the STACK, outermost layer first: rank descending is
    // the board cross-section as a CAM engineer reads it, and it is the same
    // order the canvas paints (reversed), so the layer list explains the
    // picture instead of contradicting it.
    m_table->setSortingEnabled(true);
    m_table->horizontalHeader()->setSectionsClickable(true);
    m_table->sortByColumn(ColRank, Qt::DescendingOrder);
    // Right-click: Gerber-role assignment (and whatever lands there next).
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QTableWidget::customContextMenuRequested, this,
            &LayerPanel::showContextMenu);

    auto* addBtn = new QPushButton(QStringLiteral("+"), this);
    auto* delBtn = new QPushButton(QStringLiteral("−"), this);
    auto* upBtn = new QPushButton(QStringLiteral("▲"), this);
    auto* downBtn = new QPushButton(QStringLiteral("▼"), this);
    addBtn->setFixedWidth(28);
    delBtn->setFixedWidth(28);
    upBtn->setFixedWidth(28);
    downBtn->setFixedWidth(28);
    upBtn->setToolTip(QStringLiteral("Move layer up the stack (painted later, on top)"));
    downBtn->setToolTip(QStringLiteral("Move layer down the stack (painted earlier)"));

    auto* buttons = new QHBoxLayout;
    buttons->addWidget(addBtn);
    buttons->addWidget(delBtn);
    buttons->addSpacing(8);
    buttons->addWidget(upBtn);
    buttons->addWidget(downBtn);
    buttons->addStretch(1);

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addWidget(m_table, 1);

    // PCBVIS — the five object families of pcb/ObjectTypes.h. These are
    // RENDER filters: unticking "tracks" hides every track and arc of the
    // canvas (and makes them unpickable) without touching the document.
    auto* typeRow = new QHBoxLayout;
    typeRow->addWidget(new QLabel(QStringLiteral("Objects:"), this));
    struct TypeSpec {
        const char* kind;
        const char* label;
        const char* tip;
    };
    static const TypeSpec kTypes[] = {
        {"tracks", "Tracks", "Routed copper: tracks and arcs (pcb.role track/arc)"},
        {"vias", "Vias", "Vias through the stack (pcb.role via)"},
        {"pads", "Pads", "Component pads (pcb.role pad)"},
        {"texts", "Texts", "Texts, designators and comments"},
        {"regions", "Regions", "Polygon pours, fills and their holes"},
    };
    for (int i = 0; i < 5; ++i) {
        auto* box = new QCheckBox(QString::fromLatin1(kTypes[i].label), this);
        box->setChecked(true);
        box->setToolTip(QString::fromLatin1(kTypes[i].tip));
        const QString kind = QString::fromLatin1(kTypes[i].kind);
        connect(box, &QCheckBox::toggled, this, [this, kind](bool on) {
            if (m_refreshing || !m_canvas)
                return;
            m_canvas->setObjectKindVisible(kind, on);
        });
        m_typeChecks[i] = box;
        typeRow->addWidget(box);
    }
    typeRow->addStretch(1);
    layout->addLayout(typeRow);
    layout->addLayout(buttons);

    connect(addBtn, &QPushButton::clicked, this, &LayerPanel::addLayerClicked);
    connect(delBtn, &QPushButton::clicked, this, &LayerPanel::removeLayerClicked);
    connect(upBtn, &QPushButton::clicked, this, [this] { moveLayerClicked(+1); });
    connect(downBtn, &QPushButton::clicked, this, [this] { moveLayerClicked(-1); });
    connect(m_table, &QTableWidget::cellChanged, this, &LayerPanel::cellChanged);
    connect(m_table, &QTableWidget::cellClicked, this, &LayerPanel::cellClicked);
}

void LayerPanel::attach(Document* doc)
{
    m_doc = doc;
    refresh();
}

void LayerPanel::setCanvas(CanvasWidget* canvas)
{
    m_canvas = canvas;
    refreshObjectTypes();
}

void LayerPanel::refreshObjectTypes()
{
    if (!m_canvas)
        return;
    const bool wasRefreshing = m_refreshing;
    m_refreshing = true;
    for (QCheckBox* box : m_typeChecks) {
        if (!box)
            continue;
        box->setChecked(m_canvas->objectKindVisible(box->text().toLower()));
    }
    m_refreshing = wasRefreshing;
}

void LayerPanel::refresh()
{
    if (!m_doc)
        return;
    m_refreshing = true;
    const bool wasSorted = m_table->isSortingEnabled();
    m_table->setSortingEnabled(false); // populate by index, then re-sort
    const auto& layers = m_doc->layers();
    m_table->setRowCount(int(layers.size()));
    for (int row = 0; row < int(layers.size()); ++row) {
        const Layer& l = layers[size_t(row)];

        auto* current = new QTableWidgetItem;
        current->setFlags(Qt::ItemIsEnabled);
        current->setText(l.id == m_doc->currentLayer() ? QStringLiteral("✔") : QString());
        current->setTextAlignment(Qt::AlignCenter);
        current->setData(Qt::UserRole, qlonglong(l.id));
        m_table->setItem(row, ColCurrent, current);

        auto* name = new QTableWidgetItem(l.name);
        if (l.id == 0)
            name->setFlags(name->flags() & ~Qt::ItemIsEditable);
        m_table->setItem(row, ColName, name);

        auto* color = new QTableWidgetItem;
        color->setFlags(Qt::ItemIsEnabled);
        color->setBackground(QColor::fromRgb(l.rgb));
        m_table->setItem(row, ColColor, color);

        auto* visible = new QTableWidgetItem;
        visible->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        visible->setCheckState(l.visible ? Qt::Checked : Qt::Unchecked);
        m_table->setItem(row, ColVisible, visible);

        auto* locked = new QTableWidgetItem;
        locked->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        locked->setCheckState(l.locked ? Qt::Checked : Qt::Unchecked);
        m_table->setItem(row, ColLocked, locked);

        // EditRole as int so header sorting is numeric, not lexicographic.
        auto* alpha = new QTableWidgetItem;
        alpha->setData(Qt::EditRole, l.alpha);
        alpha->setToolTip(QStringLiteral("Compositing opacity %: 100 = opaque"));
        m_table->setItem(row, ColAlpha, alpha);

        auto* rank = new QTableWidgetItem;
        rank->setData(Qt::EditRole, l.rank);
        rank->setToolTip(QStringLiteral("Paint rank: lower paints first"));
        m_table->setItem(row, ColRank, rank);

        auto* role = new QTableWidgetItem(l.gerberRole);
        role->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        role->setToolTip(QStringLiteral("Gerber role — right-click to set"));
        m_table->setItem(row, ColRole, role);
    }
    m_table->setSortingEnabled(wasSorted);
    m_refreshing = false;
    refreshObjectTypes();
}

void LayerPanel::addLayerClicked()
{
    if (!m_doc)
        return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("New layer"),
                                               QStringLiteral("Layer name:"),
                                               QLineEdit::Normal, {}, &ok);
    if (!ok)
        return; // user cancelled
    if (name.trimmed().isEmpty()) {
        QMessageBox::information(this, QStringLiteral("No name"),
                                 QStringLiteral("Layer name cannot be empty."));
        return;
    }
    if (m_doc->layerByName(name)) {
        QMessageBox::information(this, QStringLiteral("Layer exists"),
                                 QStringLiteral("A layer named '%1' already exists.").arg(name));
        return;
    }
    m_doc->ensureLayer(name.trimmed());
    refresh();
    emit layersChanged();
}

LayerId LayerPanel::layerIdAtRow(int row) const
{
    if (row < 0 || row >= m_table->rowCount())
        return -1;
    return m_table->item(row, ColCurrent)->data(Qt::UserRole).toLongLong();
}

void LayerPanel::moveLayerClicked(int delta)
{
    if (!m_doc)
        return;
    const int row = m_table->currentRow();
    if (row < 0) {
        QMessageBox::information(
            this, QStringLiteral("No layer selected"),
            QStringLiteral("Click a layer in the list first, then ▲/▼."));
        return;
    }
    const LayerId id = layerIdAtRow(row);
    if (m_doc->moveLayerPaintOrder(id, delta)) {
        refresh();
        // Keep the moved layer selected (rows may have re-sorted).
        for (int r = 0; r < m_table->rowCount(); ++r)
            if (layerIdAtRow(r) == id)
                m_table->setCurrentCell(r, ColName);
        emit layersChanged();
    }
}

void LayerPanel::showContextMenu(const QPoint& pos)
{
    if (!m_doc)
        return;
    const int row = m_table->rowAt(pos.y());
    if (row < 0)
        return;
    const LayerId id = layerIdAtRow(row);
    const Layer* l = m_doc->layer(id);
    if (!l)
        return;

    QMenu menu(this);
    QMenu* roleMenu = menu.addMenu(QStringLiteral("Set Gerber role"));
    for (const GerberRoleSpec& spec : gerberRoleSpecs()) {
        QAction* a = roleMenu->addAction(spec.token);
        a->setCheckable(true);
        a->setChecked(l->gerberRole == spec.token);
    }
    roleMenu->addSeparator();
    QAction* noneAct = roleMenu->addAction(QStringLiteral("None"));
    noneAct->setCheckable(true);
    noneAct->setChecked(l->gerberRole.isEmpty());

    QAction* chosen = menu.exec(m_table->viewport()->mapToGlobal(pos));
    if (!chosen || chosen->menu())
        return;
    // Same semantics as the LAYER ... ROLE command: a real role recolors the
    // layer to the role palette and moves it to the role's paint rank.
    applyGerberRole(*m_doc, id, chosen == noneAct ? QString() : chosen->text());
    refresh();
    emit layersChanged();
}

void LayerPanel::removeLayerClicked()
{
    if (!m_doc)
        return;
    const int row = m_table->currentRow();
    if (row < 0) {
        QMessageBox::information(
            this, QStringLiteral("No layer selected"),
            QStringLiteral("Click a layer in the list first, then −."));
        return;
    }
    const LayerId id = m_table->item(row, ColCurrent)->data(Qt::UserRole).toLongLong();
    if (!m_doc->removeLayer(id)) {
        QMessageBox::information(
            this, QStringLiteral("Cannot remove"),
            QStringLiteral("Layer 0, the current layer, and non-empty layers "
                           "cannot be removed."));
        return;
    }
    refresh();
    emit layersChanged();
}

void LayerPanel::cellClicked(int row, int column)
{
    if (!m_doc || m_refreshing)
        return;
    const LayerId id = m_table->item(row, ColCurrent)->data(Qt::UserRole).toLongLong();
    const Layer* l = m_doc->layer(id);
    if (!l)
        return;

    if (column == ColCurrent) {
        m_doc->setCurrentLayer(id);
        refresh();
        emit layersChanged();
    } else if (column == ColColor) {
        const QColor c =
            QColorDialog::getColor(QColor::fromRgb(l->rgb), this, QStringLiteral("Layer color"));
        if (c.isValid()) {
            m_doc->setLayerProps(id, c.rgb() & 0xFFFFFF, l->visible, l->locked);
            refresh();
            emit layersChanged();
        }
    }
}

void LayerPanel::cellChanged(int row, int column)
{
    if (!m_doc || m_refreshing)
        return;
    const LayerId id = m_table->item(row, ColCurrent)->data(Qt::UserRole).toLongLong();
    Layer* l = nullptr;
    for (const Layer& candidate : m_doc->layers())
        if (candidate.id == id)
            l = const_cast<Layer*>(&candidate);
    if (!l)
        return;

    if (column == ColVisible || column == ColLocked) {
        const bool visible = m_table->item(row, ColVisible)->checkState() == Qt::Checked;
        const bool locked = m_table->item(row, ColLocked)->checkState() == Qt::Checked;
        // A tick on a row that is part of a multi-row selection applies to
        // the WHOLE selection: that is what the multi-select is for.
        QVector<int> rows{row};
        const QModelIndexList sel = m_table->selectionModel()->selectedRows();
        bool rowInSelection = false;
        for (const QModelIndex& index : sel)
            rowInSelection = rowInSelection || index.row() == row;
        if (rowInSelection && sel.size() > 1) {
            rows.clear();
            for (const QModelIndex& index : sel)
                rows.append(index.row());
        }
        m_refreshing = true;
        for (const int r : rows) {
            const LayerId target = layerIdAtRow(r);
            const Layer* lt = m_doc->layer(target);
            if (!lt)
                continue;
            m_doc->setLayerProps(target, lt->rgb, visible, locked);
            if (QTableWidgetItem* vi = m_table->item(r, ColVisible))
                vi->setCheckState(visible ? Qt::Checked : Qt::Unchecked);
            if (QTableWidgetItem* li = m_table->item(r, ColLocked))
                li->setCheckState(locked ? Qt::Checked : Qt::Unchecked);
        }
        m_refreshing = false;
        emit layersChanged();
    } else if (column == ColAlpha) {
        bool ok = false;
        const int alpha = m_table->item(row, ColAlpha)->text().toInt(&ok);
        if (ok)
            m_doc->setLayerAlpha(id, alpha); // Document clamps to 0..100
        refresh(); // redisplay the clamped/reverted value
        emit layersChanged();
    } else if (column == ColRank) {
        bool ok = false;
        const int rank = m_table->item(row, ColRank)->text().toInt(&ok);
        if (ok)
            m_doc->setLayerRank(id, rank);
        refresh();
        emit layersChanged();
    } else if (column == ColName && id != 0) {
        const QString newName = m_table->item(row, ColName)->text().trimmed();
        if (newName == l->name) {
            refresh(); // no-op rename (or whitespace trim): just redisplay
        } else if (newName.isEmpty()) {
            refresh(); // revert display BEFORE the modal box re-fires signals
            QMessageBox::information(
                this, QStringLiteral("Rename cancelled"),
                QStringLiteral("Layer name cannot be empty."));
        } else if (m_doc->layerByName(newName)) {
            refresh();
            QMessageBox::information(
                this, QStringLiteral("Rename cancelled"),
                QStringLiteral("A layer named '%1' already exists.").arg(newName));
        } else {
            l->name = newName;
            refresh();
        }
        emit layersChanged();
    }
}

} // namespace viki
