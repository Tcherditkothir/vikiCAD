#include "PropertiesPanel.h"

#include <algorithm>
#include <cmath>

#include <QColorDialog>
#include <QComboBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>

#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/RectProfile.h"
#include "pcb/Inspect.h"
#include "sch/Props.h"
#include "solid/SolidEntity.h"

namespace viki {

PropertiesPanel::PropertiesPanel(QWidget* parent)
    : QWidget(parent)
{
    m_countLabel = new QLabel(QStringLiteral("No selection"), this);
    m_layerCombo = new QComboBox(this);
    m_colorBtn = new QPushButton(QStringLiteral("Pick..."), this);
    m_byLayerBtn = new QPushButton(QStringLiteral("ByLayer"), this);

    auto* colorRow = new QWidget(this);
    auto* colorLayout = new QHBoxLayout(colorRow);
    colorLayout->setContentsMargins(0, 0, 0, 0);
    colorLayout->addWidget(m_colorBtn, 1);
    colorLayout->addWidget(m_byLayerBtn, 1);

    m_geomTable = new QTableWidget(this);
    m_geomTable->setColumnCount(2);
    m_geomTable->setHorizontalHeaderLabels({QStringLiteral("Prop"), QStringLiteral("Value")});
    m_geomTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_geomTable->verticalHeader()->setVisible(false);
    m_geomTable->setMinimumHeight(160);

    // S3.3 — the IN-PLACE value editor. A schematic edit is bound to the
    // selection, never to a modal dialog: this field is the keyboard target,
    // Enter applies the typed value to every selected component in ONE
    // transaction (see sch::setSchProp). Hidden for a selection that holds no
    // component.
    m_valueEdit = new QLineEdit(this);
    m_valueEdit->setPlaceholderText(QStringLiteral("valeur de la sélection"));
    m_valueEdit->setToolTip(QStringLiteral(
        "Valeur appliquée à TOUS les composants sélectionnés (une transaction, "
        "un seul ctrl+z la défait). Entrée applique."));

    auto* form = new QFormLayout(this);
    form->setContentsMargins(6, 6, 6, 6);
    form->addRow(m_countLabel);
    form->addRow(QStringLiteral("Layer:"), m_layerCombo);
    form->addRow(QStringLiteral("Color:"), colorRow);
    form->addRow(QStringLiteral("Value:"), m_valueEdit);
    form->addRow(m_geomTable);
    m_form = form;

    connect(m_geomTable, &QTableWidget::cellChanged, this,
            &PropertiesPanel::geometryCellChanged);
    connect(m_valueEdit, &QLineEdit::editingFinished, this,
            &PropertiesPanel::applyValueEdit);
    connect(m_layerCombo, &QComboBox::activated, this, &PropertiesPanel::layerPicked);
    connect(m_colorBtn, &QPushButton::clicked, this, &PropertiesPanel::colorClicked);
    connect(m_byLayerBtn, &QPushButton::clicked, this, &PropertiesPanel::byLayerClicked);
}

void PropertiesPanel::attach(Document* doc, SelectionSet* selection)
{
    m_doc = doc;
    m_selection = selection;
    refresh();
}

void PropertiesPanel::refresh()
{
    if (!m_doc || !m_selection)
        return;
    m_refreshing = true;

    m_layerCombo->clear();
    for (const Layer& l : m_doc->layers())
        m_layerCombo->addItem(l.name, qlonglong(l.id));

    const size_t n = m_selection->size();
    const bool has = n > 0;
    m_countLabel->setText(has ? QStringLiteral("%1 selected").arg(n)
                              : QStringLiteral("No selection"));
    m_layerCombo->setEnabled(has);
    m_colorBtn->setEnabled(has);
    m_byLayerBtn->setEnabled(has);

    if (has) {
        // Show the common layer if the whole selection shares one.
        LayerId common = -1;
        bool same = true;
        for (const EntityId id : m_selection->ids()) {
            const Entity* e = m_doc->entity(id);
            if (!e)
                continue;
            if (common == -1)
                common = e->layerId();
            else
                same = same && (common == e->layerId());
        }
        if (same && common >= 0)
            m_layerCombo->setCurrentIndex(m_layerCombo->findData(qlonglong(common)));
        else
            m_layerCombo->setCurrentIndex(-1);
    }
    rebuildGeometryTable();
    m_refreshing = false;
    syncValueEditor();
}

// The value field follows the selection. It shows the group's common value, and
// when the selection IS a group of components that agree on their value it takes
// the keyboard: select 5 capacitors with one rubber band, type the value, Enter.
// That is the whole point of S3.3 — no click on the field, no dialog, and the
// edit is one transaction (sch::setSchProp), so one ctrl+z takes it back.
void PropertiesPanel::syncValueEditor()
{
    if (!m_valueEdit)
        return;
    const std::vector<EntityId> ids = m_selection ? m_selection->ids()
                                                  : std::vector<EntityId>{};
    const bool hasComps = !m_schProps.items.empty();
    if (m_form)
        m_form->setRowVisible(m_valueEdit, hasComps);
    m_valueEdit->setEnabled(hasComps);

    if (!hasComps) {
        if (!m_valueEdit->hasFocus())
            m_valueEdit->clear();
        m_lastSelection = ids;
        return;
    }

    QString common;
    const bool homog = m_schProps.homogeneous(sch::SchField::Value, &common);
    if (!m_valueEdit->hasFocus()) // never overwrite what is being typed
        m_valueEdit->setText(homog ? common : QString());
    m_valueEdit->setPlaceholderText(
        homog ? QStringLiteral("valeur des %1 composant(s) sélectionné(s)")
                    .arg(m_schProps.items.size())
              : QStringLiteral("valeurs mixtes (%1) — la valeur tapée les remplace "
                               "toutes")
                    .arg(m_schProps.items.size()));

    const bool selectionChanged = ids != m_lastSelection;
    m_lastSelection = ids;
    if (!selectionChanged || m_schProps.items.size() < 2 || !homog)
        return;
    if (!m_valueEdit->isVisible())
        return;
    m_valueEdit->setFocus(Qt::OtherFocusReason);
    m_valueEdit->selectAll();
}

void PropertiesPanel::applyValueEdit()
{
    if (m_refreshing || !m_doc || !m_selection || m_schProps.items.empty())
        return;
    const QString text = m_valueEdit->text().trimmed();
    QString common;
    if (m_schProps.homogeneous(sch::SchField::Value, &common) && text == common)
        return; // focus left the field without a new value: nothing to do
    if (text.isEmpty()) {
        emit feedback(QStringLiteral("Value: an empty value is not an edit — "
                                     "nothing changed"));
        syncValueEditor();
        return;
    }
    const sch::SchPropEdit r =
        sch::setSchProp(*m_doc, m_selection->ids(), sch::SchField::Value, text);
    if (!r.ok) {
        emit feedback(QStringLiteral("Value: %1").arg(r.error));
        syncValueEditor();
        return;
    }
    for (const QString& note : r.notes)
        emit feedback(note);
    if (r.changed > 0) {
        emit propertiesApplied();
        // The edit landed: the keyboard goes back to the canvas, so the next
        // `ctrl+z` is the DOCUMENT's undo (a focused QLineEdit would swallow it
        // as its own text undo — measured pitfall).
        emit focusCanvasRequested();
    }
    refresh(); // repaint the rows with the new value(s)
}

namespace {
// Leaf JSON values we expose for editing; nested arrays (vertices, rings)
// show as read-only summaries.
bool isPointArray(const QJsonValue& v)
{
    return v.isArray() && v.toArray().size() == 2 && v.toArray().at(0).isDouble();
}
} // namespace

void PropertiesPanel::rebuildGeometryTable()
{
    m_geomTable->blockSignals(true);
    m_geomTable->setRowCount(0);
    m_featureParams.clear();
    m_featureRowStart = -1;
    m_originRowStart = -1;
    m_rectRowStart = -1;
    m_schRowStart = -1;
    int row = 0;
    const auto addRow = [&](const QString& key, const QString& value, bool editable) {
        m_geomTable->insertRow(row);
        auto* k = new QTableWidgetItem(key);
        k->setFlags(Qt::ItemIsEnabled);
        m_geomTable->setItem(row, 0, k);
        auto* val = new QTableWidgetItem(value);
        if (!editable)
            val->setFlags(Qt::ItemIsEnabled);
        m_geomTable->setItem(row, 1, val);
        ++row;
    };

    // ---- S3.3 — the ELECTRICAL properties of the selection (any size: a group
    // edit shows ONE value when the group agrees, and says so when it does not).
    m_schProps = sch::SchPropSet{};
    if (m_doc && m_selection && !m_selection->isEmpty()) {
        m_schProps = sch::readSchProps(*m_doc, m_selection->ids());
    }
    if (!m_schProps.items.empty()) {
        m_schRowStart = row;
        const int n = int(m_schProps.items.size());
        const auto shown = [&](sch::SchField f) -> QString {
            QString common;
            if (m_schProps.homogeneous(f, &common))
                return common.isEmpty() ? QStringLiteral("—") : common;
            return QStringLiteral("<%1 valeurs différentes>").arg(n);
        };
        addRow(sch::schFieldLabel(sch::SchField::Symbol), shown(sch::SchField::Symbol),
               false);
        addRow(sch::schFieldLabel(sch::SchField::Designator),
               n == 1 ? shown(sch::SchField::Designator)
                      : QStringLiteral("%1 composants").arg(n),
               false);
        addRow(sch::schFieldLabel(sch::SchField::Value), shown(sch::SchField::Value), false);
        addRow(sch::schFieldLabel(sch::SchField::Footprint),
               shown(sch::SchField::Footprint), false);
        // Connectivity (S2) and the board's design model (S6) — READ-ONLY: a net
        // class belongs to the class table, not to one component.
        QString net, cls, rule;
        if (n == 1) {
            net = m_schProps.items.front().net;
            cls = m_schProps.items.front().netClass;
            const sch::ComponentProps& c = m_schProps.items.front();
            if (!c.ruleName.isEmpty())
                rule = QStringLiteral("%1 — %2").arg(c.ruleKind, c.ruleName);
        }
        addRow(QStringLiteral("Net"), net.isEmpty() ? QStringLiteral("—") : net, false);
        addRow(QStringLiteral("Classe de net"), cls.isEmpty() ? QStringLiteral("—") : cls,
               false);
        addRow(QStringLiteral("Règle"), rule.isEmpty() ? QStringLiteral("—") : rule, false);
        if (n == 1 && !m_schProps.items.front().ruleNote.isEmpty())
            addRow(QStringLiteral("Note règle"), m_schProps.items.front().ruleNote, false);
    }

    if (m_selection && m_selection->size() == 1 && m_doc) {
        const Entity* e = m_doc->entity(m_selection->ids().front());
        if (e) {
            const QJsonObject geom = e->toJson()[QStringLiteral("geom")].toObject();
            addRow(QStringLiteral("type"), QLatin1String(e->typeName()), false);
            addRow(QStringLiteral("id"), QString::number(e->id()), false);
            // --- E2 — the PCB inspector: what the board model knows about this
            // object, then what it belongs to. The role/layer/net/component rows
            // come from pcb/Inspect (the same fields PCBINSPECT prints and the
            // status bar summarises), and the two roll-ups answer the question a
            // selection actually asks — "which net is this, and which footprint".
            // READ-ONLY: connectivity is rebuilt from the tags, never edited here.
            if (pcb::isBoard(*m_doc)) {
                const pcb::ObjectInfo info = pcb::inspectObject(*m_doc, e->id());
                if (info.valid && !info.role.isEmpty()) {
                    addRow(QStringLiteral("pcb rôle"), info.role, false);
                    addRow(QStringLiteral("pcb couche"),
                           QStringLiteral("%1 (Altium %2, rang %3)")
                               .arg(info.layerName,
                                    info.layerNumber >= 0
                                        ? QString::number(info.layerNumber)
                                        : QStringLiteral("—"))
                               .arg(info.layerRank),
                           false);
                    addRow(QStringLiteral("pcb net"),
                           info.net.isEmpty() ? QStringLiteral("—") : info.net, false);
                    if (!info.pad.isEmpty())
                        addRow(QStringLiteral("pcb pastille"), info.pad, false);
                    if (!info.component.isEmpty())
                        addRow(QStringLiteral("pcb composant"), info.component, false);
                    if (!info.text.isEmpty())
                        addRow(QStringLiteral("pcb texte"), info.text, false);
                    if (!info.net.isEmpty()) {
                        const pcb::NetInfo net = pcb::inspectNet(*m_doc, info.net);
                        addRow(QStringLiteral("net membres"), net.summary(), false);
                        if (!net.padRefs.isEmpty()) {
                            // A GND net has 47 pads: show the first 16 and say how
                            // many are left, so the row stays readable and the
                            // count is still exact. PCBINSPECT NET prints all.
                            const int shown = int(std::min<qsizetype>(net.padRefs.size(), 16));
                            QString pads = net.padRefs.mid(0, shown).join(QLatin1Char(' '));
                            if (net.padRefs.size() > shown)
                                pads += QStringLiteral(" … (+%1)")
                                            .arg(net.padRefs.size() - shown);
                            addRow(QStringLiteral("net pastilles"), pads, false);
                        }
                    }
                    if (!info.component.isEmpty()) {
                        const pcb::ComponentInfo comp =
                            pcb::inspectComponent(*m_doc, info.component);
                        addRow(QStringLiteral("composant empreinte"),
                               comp.footprint.isEmpty()
                                   ? QStringLiteral("inconnue (pas de table dans ce document)")
                                   : comp.footprint,
                               false);
                        addRow(QStringLiteral("composant couche"),
                               comp.layer.isEmpty() ? QStringLiteral("—") : comp.layer, false);
                        addRow(QStringLiteral("composant pastilles"),
                               QStringLiteral("%1 (%2)")
                                   .arg(comp.padNames.size())
                                   .arg(comp.padNames.join(QLatin1Char(' '))),
                               false);
                    }
                }
            }
            // --- Gerber/Excellon inspector (G2): a fab-file entity tells
            // its CAM story — D-code + aperture (from the layer's persisted
            // aperture table), polarity, drill tool + plating, layer role.
            // Read-only: this is imported fabrication data.
            {
                const Layer* layer = m_doc->layer(e->layerId());
                const QJsonObject& extra = e->extra();
                const QJsonValue dcode = extra.value(QLatin1String("dcode"));
                if (dcode.isDouble()) {
                    const QString code =
                        QStringLiteral("D%1").arg(dcode.toInt());
                    addRow(QStringLiteral("gerber D-code"), code, false);
                    if (layer) {
                        const QJsonObject ap =
                            layer->camMeta.value(QLatin1String("apertures"))
                                .toObject()
                                .value(code)
                                .toObject();
                        if (!ap.isEmpty())
                            addRow(QStringLiteral("gerber aperture"),
                                   ap.value(QLatin1String("desc")).toString(),
                                   false);
                    }
                }
                const bool isRegion =
                    dynamic_cast<const HatchEntity*>(e) && layer &&
                    !layer->camMeta.value(QLatin1String("apertures"))
                         .toObject()
                         .isEmpty();
                if (isRegion)
                    addRow(QStringLiteral("gerber region"),
                           QStringLiteral("G36/G37 filled contour"), false);
                if (dcode.isDouble() || isRegion)
                    addRow(QStringLiteral("gerber polarity"),
                           extra.value(QLatin1String("gpol")).toString() ==
                                   QLatin1String("C")
                               ? QStringLiteral("clear (LPC, erases below)")
                               : QStringLiteral("dark"),
                           false);
                const QString tool =
                    extra.value(QLatin1String("tool")).toString();
                if (!tool.isEmpty()) {
                    const auto* c = dynamic_cast<const CircleEntity*>(e);
                    addRow(QStringLiteral("drill tool"),
                           c ? QStringLiteral("%1  d=%2 mm")
                                   .arg(tool)
                                   .arg(c->radius() * 2.0, 0, 'f', 3)
                             : tool,
                           false);
                }
                if (extra.contains(QLatin1String("plated")))
                    addRow(QStringLiteral("drill plating"),
                           extra.value(QLatin1String("plated")).toBool()
                               ? QStringLiteral("plated (PTH)")
                               : QStringLiteral("non-plated (NPTH)"),
                           false);
                if (layer && !layer->gerberRole.isEmpty())
                    addRow(QStringLiteral("layer role"),
                           QStringLiteral("%1 (%2)")
                               .arg(layer->gerberRole, layer->name),
                           false);
            }
            // Rectangle inspector (usage fix 2026-07-23): a closed 4-vertex
            // square-cornered polyline (any orientation) edits as Length x
            // Height — the natural dimensions instead of raw vertex arrays.
            // Anchor/axis conventions: core/doc/RectProfile.h.
            if (const auto* pl = dynamic_cast<const PolylineEntity*>(e)) {
                if (const auto rect = rectProfileOf(*pl)) {
                    m_rectRowStart = row;
                    addRow(QStringLiteral("rectangle length"),
                           QString::number(rect->length(), 'f', 4), true);
                    addRow(QStringLiteral("rectangle height"),
                           QString::number(rect->height(), 'f', 4), true);
                    addRow(QStringLiteral("rectangle area"),
                           QString::number(rect->area(), 'f', 4), false);
                }
            }
            for (auto it = geom.begin(); it != geom.end(); ++it) {
                if (it.key() == QLatin1String("brep"))
                    continue; // huge base64 BREP blob — not human-editable
                const QJsonValue v = it.value();
                if (v.isDouble())
                    addRow(it.key(), QString::number(v.toDouble(), 'f', 4), true);
                else if (v.isString())
                    addRow(it.key(), v.toString(), true);
                else if (v.isBool())
                    addRow(it.key(), v.toBool() ? QStringLiteral("1")
                                                : QStringLiteral("0"), true);
                else if (isPointArray(v))
                    addRow(it.key(),
                           QStringLiteral("%1, %2")
                               .arg(v.toArray().at(0).toDouble(), 0, 'f', 4)
                               .arg(v.toArray().at(1).toDouble(), 0, 'f', 4),
                           true);
                else if (v.isArray())
                    addRow(it.key(),
                           QStringLiteral("(%1 items)").arg(v.toArray().size()), false);
            }
            // Feature parameters (Fusion parity): a solid with a parametric
            // history exposes each node's editable scalars, e.g.
            // "hole 2: diameter". Edited through the FeatureTree setters +
            // regenerateFeatures, not through the geom JSON.
            if (const auto* solid = dynamic_cast<const SolidEntity*>(e)) {
                // Where the solid IS: its bounding-box origin corner. Editing
                // a coordinate translates the solid there (typed move).
                m_originRowStart = row;
                addRow(QStringLiteral("origin x"),
                       QString::number(solid->bounds().min.x, 'f', 4), true);
                addRow(QStringLiteral("origin y"),
                       QString::number(solid->bounds().min.y, 'f', 4), true);
                addRow(QStringLiteral("origin z"),
                       QString::number(solid->zMin(), 'f', 4), true);
                if (solid->features && solid->features->count() > 0) {
                    m_featureParams = featureparams::list(*solid->features);
                    if (!m_featureParams.empty())
                        m_featureRowStart = row;
                    for (const auto& p : m_featureParams)
                        addRow(p.label, QString::number(p.value, 'f', 4), true);
                }
            }
        }
    }
    m_geomTable->blockSignals(false);
}

QJsonArray PropertiesPanel::tableRows() const
{
    QJsonArray rows;
    for (int r = 0; r < m_geomTable->rowCount(); ++r) {
        const QTableWidgetItem* k = m_geomTable->item(r, 0);
        const QTableWidgetItem* v = m_geomTable->item(r, 1);
        rows.append(QJsonArray{k ? k->text() : QString(),
                               v ? v->text() : QString()});
    }
    return rows;
}

void PropertiesPanel::geometryCellChanged(int row, int column)
{
    if (m_refreshing || column != 1 || !m_doc || !m_selection ||
        m_selection->size() != 1)
        return;
    if (m_featureRowStart >= 0 && row >= m_featureRowStart) {
        applyFeatureEdit(row - m_featureRowStart);
        return;
    }
    if (m_originRowStart >= 0 && row >= m_originRowStart &&
        row < m_originRowStart + 3) {
        applyOriginEdit(row - m_originRowStart);
        return;
    }
    if (m_rectRowStart >= 0 && row >= m_rectRowStart &&
        row < m_rectRowStart + 2) { // length/height only; area is read-only
        applyRectEdit(row - m_rectRowStart);
        return;
    }
    const EntityId id = m_selection->ids().front();
    Entity* probe = m_doc->entity(id);
    if (!probe) {
        emit feedback(
            QStringLiteral("property edit ignored: the entity no longer exists"));
        return;
    }
    const QString key = m_geomTable->item(row, 0)->text();
    const QString text = m_geomTable->item(row, 1)->text().trimmed();

    QJsonObject full = probe->toJson();
    QJsonObject geom = full[QStringLiteral("geom")].toObject();
    if (!geom.contains(key)) {
        emit feedback(QStringLiteral("'%1' is not an editable property").arg(key));
        rebuildGeometryTable(); // revert display
        return;
    }
    const QJsonValue old = geom[key];
    QJsonValue next = old;
    bool ok = false;
    if (old.isDouble()) {
        const double d = text.toDouble(&ok);
        if (ok)
            next = d;
    } else if (old.isString()) {
        QString content = text;
        content.replace(QLatin1String("\\n"), QLatin1String("\n"));
        next = content;
        ok = true;
    } else if (old.isBool()) {
        next = (text == QLatin1String("1") ||
                text.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        ok = true;
    } else if (isPointArray(old)) {
        const QStringList parts = text.split(QLatin1Char(','));
        if (parts.size() == 2) {
            bool okX = false, okY = false;
            const double x = parts[0].trimmed().toDouble(&okX);
            const double y = parts[1].trimmed().toDouble(&okY);
            if (okX && okY) {
                next = QJsonArray{x, y};
                ok = true;
            }
        }
    }
    if (!ok) {
        emit feedback(QStringLiteral("%1: \"%2\" is not a valid value — edit "
                                     "reverted")
                          .arg(key)
                          .arg(text));
        rebuildGeometryTable(); // revert display
        return;
    }
    geom[key] = next;
    full[QStringLiteral("geom")] = geom;

    TransactionScope scope(*m_doc, QStringLiteral("PROPERTIES"));
    try {
        if (Entity* e = m_doc->beginModify(id)) {
            e->fromJson(full);
            m_doc->endModify(id);
        }
        scope.commit();
    } catch (const std::exception& ex) {
        scope.rollback();
        emit feedback(QStringLiteral("property edit failed: %1")
                          .arg(QString::fromUtf8(ex.what())));
        rebuildGeometryTable();
        return;
    }
    emit propertiesApplied();
    rebuildGeometryTable();
}

// One feature-parameter edit: set the param via the FeatureTree setter and
// replay the history, all inside a single journaled transaction. If the
// regeneration fails the param is reverted and the transaction rolled back —
// the solid never adopts a broken shape.
void PropertiesPanel::applyFeatureEdit(int paramIndex)
{
    if (paramIndex < 0 ||
        paramIndex >= static_cast<int>(m_featureParams.size()))
        return;
    const featureparams::Param p =
        m_featureParams[static_cast<size_t>(paramIndex)];
    const int row = m_featureRowStart + paramIndex;
    const QString text = m_geomTable->item(row, 1)->text().trimmed();
    bool numOk = false;
    const double value = text.toDouble(&numOk);
    // No positivity check here: centre coordinates are legitimately signed.
    // featureparams::set enforces per-parameter validity (lengths > 0).
    if (!numOk) {
        emit feedback(QStringLiteral("%1: \"%2\" is not a number — edit reverted")
                          .arg(p.label)
                          .arg(text));
        rebuildGeometryTable(); // revert display
        return;
    }
    const EntityId id = m_selection->ids().front();

    TransactionScope scope(*m_doc, QStringLiteral("FEATURE EDIT"));
    bool applied = false;
    QString error;
    try {
        if (Entity* e = m_doc->beginModify(id)) {
            auto* solid = dynamic_cast<SolidEntity*>(e);
            if (solid && solid->features &&
                featureparams::set(*solid->features, p.nodeIndex, p.name, value)) {
                if (solid->regenerateFeatures()) {
                    applied = true;
                } else {
                    // Grab the replay's reason, then put the old value back.
                    error = solid->features->regenerate().message;
                    featureparams::set(*solid->features, p.nodeIndex, p.name,
                                       p.value);
                }
            }
            m_doc->endModify(id);
        }
    } catch (const std::exception& ex) {
        applied = false;
        error = QString::fromUtf8(ex.what());
    }
    if (applied) {
        scope.commit();
        emit propertiesApplied();
    } else {
        scope.rollback();
        if (error.isEmpty())
            error = QStringLiteral("feature edit rejected");
        emit feedback(QStringLiteral("%1 = %2: %3").arg(p.label).arg(value).arg(error));
    }
    rebuildGeometryTable();
}

void PropertiesPanel::focusFeature(int nodeIndex)
{
    if (m_featureRowStart < 0)
        return;
    m_geomTable->clearSelection();
    bool first = true;
    for (size_t i = 0; i < m_featureParams.size(); ++i) {
        if (m_featureParams[i].nodeIndex != nodeIndex)
            continue;
        const int row = m_featureRowStart + int(i);
        if (auto* item = m_geomTable->item(row, 0)) {
            item->setSelected(true);
            if (auto* val = m_geomTable->item(row, 1))
                val->setSelected(true);
            if (first) {
                m_geomTable->scrollToItem(item);
                first = false;
            }
        }
    }
}

void PropertiesPanel::applyOriginEdit(int axis)
{
    if (axis < 0 || axis > 2 || m_originRowStart < 0)
        return;
    const int row = m_originRowStart + axis;
    const QString text = m_geomTable->item(row, 1)->text().trimmed();
    bool numOk = false;
    const double target = text.toDouble(&numOk);
    if (!numOk) {
        emit feedback(
            QStringLiteral("origin %1: \"%2\" is not a number — edit reverted")
                .arg(QChar(u"XYZ"[axis]))
                .arg(text));
        rebuildGeometryTable(); // revert display
        return;
    }
    const EntityId id = m_selection->ids().front();
    const auto* probe = dynamic_cast<const SolidEntity*>(m_doc->entity(id));
    if (!probe) {
        emit feedback(QStringLiteral(
            "origin edit ignored: the selected entity is not a solid"));
        return;
    }
    const double current = axis == 0   ? probe->bounds().min.x
                           : axis == 1 ? probe->bounds().min.y
                                       : probe->zMin();
    const double delta = target - current;
    if (std::fabs(delta) < 1e-12) {
        rebuildGeometryTable();
        return;
    }
    // Translate the solid so its bounding-box corner lands on the typed
    // coordinate — a "move by typing", undoable like any transaction.
    gp_Trsf t;
    t.SetTranslation(gp_Vec(axis == 0 ? delta : 0.0, axis == 1 ? delta : 0.0,
                            axis == 2 ? delta : 0.0));
    TransactionScope scope(*m_doc, QStringLiteral("MOVE"));
    try {
        if (Entity* e = m_doc->beginModify(id)) {
            if (auto* solid = dynamic_cast<SolidEntity*>(e))
                solid->applyTrsf(t);
            m_doc->endModify(id);
        }
        scope.commit();
    } catch (const std::exception& ex) {
        scope.rollback();
        emit feedback(QStringLiteral("move failed: %1")
                          .arg(QString::fromUtf8(ex.what())));
        rebuildGeometryTable();
        return;
    }
    emit propertiesApplied();
    rebuildGeometryTable();
}

// One rectangle-dimension edit: rebuild the polyline's vertices for the new
// Length x Height (anchor + own axes preserved — a rotated rectangle stays
// rotated) inside a journaled transaction. Undo restores the old vertices.
void PropertiesPanel::applyRectEdit(int which)
{
    if (which < 0 || which > 1 || m_rectRowStart < 0)
        return;
    const QString label = which == 0 ? QStringLiteral("rectangle length")
                                     : QStringLiteral("rectangle height");
    const int row = m_rectRowStart + which;
    const QString text = m_geomTable->item(row, 1)->text().trimmed();
    bool numOk = false;
    const double value = text.toDouble(&numOk);
    if (!numOk || value <= 1e-9) {
        emit feedback(QStringLiteral(
                          "%1: \"%2\" is not a positive length — edit reverted")
                          .arg(label, text));
        rebuildGeometryTable(); // revert display
        return;
    }
    const EntityId id = m_selection->ids().front();
    const auto* probe = dynamic_cast<const PolylineEntity*>(m_doc->entity(id));
    const auto rect = probe ? rectProfileOf(*probe) : std::nullopt;
    if (!rect) {
        emit feedback(QStringLiteral(
            "rectangle edit ignored: the entity is no longer a rectangle"));
        rebuildGeometryTable();
        return;
    }
    const double newLength = which == 0 ? value : rect->length();
    const double newHeight = which == 1 ? value : rect->height();

    TransactionScope scope(*m_doc, QStringLiteral("RECT EDIT"));
    bool applied = false;
    QString error = QStringLiteral("edit rejected");
    try {
        if (Entity* e = m_doc->beginModify(id)) {
            if (auto* pl = dynamic_cast<PolylineEntity*>(e))
                applied = applyRectDims(*pl, newLength, newHeight);
            m_doc->endModify(id);
        }
        if (applied)
            scope.commit();
        else
            scope.rollback();
    } catch (const std::exception& ex) {
        scope.rollback();
        applied = false;
        error = QString::fromUtf8(ex.what());
    }
    if (applied)
        emit propertiesApplied();
    else
        emit feedback(
            QStringLiteral("%1 = %2: %3").arg(label).arg(value).arg(error));
    rebuildGeometryTable();
}

void PropertiesPanel::applyToSelection(const std::function<void(Entity&)>& fn,
                                       const QString& txName)
{
    if (!m_doc || !m_selection || m_selection->isEmpty())
        return;
    TransactionScope scope(*m_doc, txName);
    try {
        for (const EntityId id : m_selection->ids()) {
            if (Entity* e = m_doc->beginModify(id)) {
                fn(*e);
                m_doc->endModify(id);
            }
        }
        scope.commit();
    } catch (const std::exception& ex) {
        scope.rollback();
        emit feedback(QStringLiteral("%1 failed: %2")
                          .arg(txName)
                          .arg(QString::fromUtf8(ex.what())));
        return;
    }
    emit propertiesApplied();
}

void PropertiesPanel::layerPicked(int index)
{
    if (m_refreshing || index < 0)
        return;
    const LayerId layer = m_layerCombo->itemData(index).toLongLong();
    applyToSelection([layer](Entity& e) { e.setLayerId(layer); },
                     QStringLiteral("LAYER CHANGE"));
}

void PropertiesPanel::colorClicked()
{
    if (m_refreshing)
        return;
    const QColor c = QColorDialog::getColor(Qt::white, this, QStringLiteral("Entity color"));
    if (!c.isValid())
        return;
    ColorSpec spec;
    spec.byLayer = false;
    spec.rgb = c.rgb() & 0xFFFFFF;
    applyToSelection([spec](Entity& e) { e.setColor(spec); }, QStringLiteral("COLOR CHANGE"));
}

void PropertiesPanel::byLayerClicked()
{
    if (m_refreshing)
        return;
    applyToSelection([](Entity& e) { e.setColor(ColorSpec{}); },
                     QStringLiteral("COLOR BYLAYER"));
}

} // namespace viki
