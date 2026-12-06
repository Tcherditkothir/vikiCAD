#include "CanvasWidget.h"

#include <algorithm>
#include <set>
#include <unordered_map>

#include <QContextMenuEvent>
#include <QCursor>
#include <QFontMetrics>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QWheelEvent>

#include "cmd/Keymap.h"
#include "doc/EntitiesEx.h"
#include "geom/Xform2d.h"
#include "pcb/LayerTable.h"
#include "render/HitTest.h"
#include "pcb/ObjectTypes.h"

namespace viki {

namespace {
const QColor kBackground(24, 26, 28);
const QColor kGridMinor(40, 43, 46);
const QColor kGridMajor(56, 60, 64);
const QColor kAxis(70, 76, 82);
const QColor kCrosshair(140, 140, 140);
const QColor kSelection(64, 200, 255);
const QColor kPreview(255, 210, 90);
const QColor kMeasure(255, 120, 200);
const QColor kSnapGlyph(80, 255, 120);
const QColor kGrip(60, 130, 246);
const QColor kRubberWindow(90, 140, 255);
const QColor kRubberCrossing(90, 220, 120);
const QColor kHover(255, 255, 255); // E2: the object a click would grab
// PCB-A3: a drag the shared rule REFUSED (moving this segment would detach a net)
// — painted in the alert colour, so the hand sees the refusal before letting go.
const QColor kRefused(235, 82, 82);

// PCB-UX1 — how long the pointer must hold still before the ratsnest of a
// drag is recomputed. This is the measured answer to « rafraîchir pendant les
// pauses du geste, pas à chaque pixel de souris »: a refresh costs the whole
// board's collection (2 ms on S5M0PCBA1, 13 ms on W0010P_V0) plus the nets the
// part actually touches, so it is worth a pause, not a pixel. 40 ms is under the
// eye's ~100 ms and well over one frame, so a moving hand never pays for it.
constexpr int kRatsnestPauseMs = 40;
} // namespace

CanvasWidget::CanvasWidget(QWidget* parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::BlankCursor);
}

void CanvasWidget::attach(Document* doc, CommandProcessor* processor, SelectionSet* selection)
{
    m_doc = doc;
    m_processor = processor;
    m_selection = selection;
    if (m_doc)
        m_doc->addChangeListener([this] { markDocumentDirty(); });
    m_staticDirty = true;
    m_ratsnestDirty = true;
    m_previewValid = false; // another document, another answer
    update();
}

void CanvasWidget::setCaption(const QString& title, const QString& detail, bool warn)
{
    if (m_caption1 == title && m_caption2 == detail && m_captionWarn == warn)
        return;
    m_caption1 = title;
    m_caption2 = detail;
    m_captionWarn = warn;
    update();
}

// Two lines over a dark plate in the top-left corner: what this view is, and
// what it is currently showing (net, selection, the link gap). Painted, not a
// QLabel, so QWidget::grab() — the `screenshot ... window` verb — carries it.
void CanvasWidget::drawCaption(QPainter& p) const
{
    if (m_caption1.isEmpty())
        return;
    QFont f = p.font();
    f.setPointSizeF(std::max(9.0, f.pointSizeF()));
    p.setFont(f);
    const QFontMetrics fm(f);
    const int pad = 6;
    const int lineH = fm.height();
    const int lines = m_caption2.isEmpty() ? 1 : 2;
    // Elided, never clipped: a caption that stops mid-word reads as a rendering
    // bug, and the pane can be half the window on a laptop.
    const int maxText = std::max(40, width() - 4 * pad);
    const QString line1 = fm.elidedText(m_caption1, Qt::ElideRight, maxText);
    const QString line2 =
        m_caption2.isEmpty() ? QString() : fm.elidedText(m_caption2, Qt::ElideRight, maxText);
    const int w = std::max(fm.horizontalAdvance(line1),
                           line2.isEmpty() ? 0 : fm.horizontalAdvance(line2));
    const QRect box(pad, pad, std::min(w + 2 * pad, width() - 2 * pad),
                    lines * lineH + 2 * pad);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(16, 18, 20, 210));
    p.drawRoundedRect(box, 3.0, 3.0);
    p.setPen(QColor(226, 230, 234));
    p.drawText(box.adjusted(pad, pad, -pad, 0), Qt::AlignLeft | Qt::AlignTop, line1);
    if (!line2.isEmpty()) {
        p.setPen(m_captionWarn ? QColor(255, 176, 64) : QColor(150, 200, 230));
        p.drawText(box.adjusted(pad, pad + lineH, -pad, 0), Qt::AlignLeft | Qt::AlignTop,
                   line2);
    }
    p.setRenderHint(QPainter::Antialiasing, false);
}

BBox2d CanvasWidget::selectionBounds() const
{
    BBox2d box;
    if (!m_doc || !m_selection)
        return box;
    for (const EntityId id : m_selection->ids()) {
        if (const Entity* e = m_doc->entity(id))
            box.expand(e->bounds());
    }
    return box;
}

// The click selection: the ONE place that decides what a press/release on an
// empty command means. Used by finishRubberBand (the mouse) and by
// simulateClick (the IPC `pick2d` gesture), so a driver cannot reach a state a
// hand cannot.
void CanvasWidget::clickSelect(const Vec2d& world, bool keepExisting)
{
    if (!m_doc || !m_selection)
        return;
    // E2 — the CAM pick: top of the layer stack first (render/HitTest.h).
    // topPickable() already skips what the view holds out of reach — a hidden
    // object family (PCBVIS), a locked layer, an M4-masked object — so a click
    // can never land on something the drawing says is out of reach.
    const EntityId id = topPickable(world);
    if (!keepExisting)
        m_selection->clear();
    if (id != kInvalidEntityId)
        m_selection->toggle(id);
}

void CanvasWidget::simulateClick(const Vec2d& world, bool keepExisting)
{
    clickSelect(world, keepExisting);
    markDocumentDirty();
    emit clicked();
    emit interaction();
}

void CanvasWidget::simulateDoubleClick(const Vec2d& world)
{
    if (!m_doc)
        return;
    const EntityId id = topPickable(world);
    if (id != kInvalidEntityId)
        emit editEntityRequested(id);
    markDocumentDirty();
    emit interaction();
}

// ------------------------------------------------------------------ PCB-A3 drag
//
// The three gestures of the card — a PART, a track SEGMENT, a track END — share
// one rule (pcb/Drag.h) and one lifecycle:
//
//   press    arms the drag on whatever the CLICK would have grabbed (the same
//            pick priority, so the two gestures cannot disagree), and the press
//            stays a selection click until the pointer actually travels;
//   move     recomputes the plan and paints it: the preview IS the plan the
//            release will write, so what you see land is what lands;
//   release  writes it in ONE transaction (one UNDO) and answers to PCBDRC.
//
// A press that never travels is a click: nothing is written, the object is
// selected, and a 4 px threshold keeps a shaky hand from moving a part.
//
// PCB-20 — SHIFT, and only Shift, means "the track END under the pointer". On a
// board a track ends inside a pad almost every time, so the plain press arms the
// PART (the click's answer, which is what lights a pad's net) and the hand that
// meant to stretch the copper has no way to say so. Shift says it. It costs the
// plain press nothing — measured on S5M0PCBA1, 94 of 202 pads would have lost
// their centre click to a blanket re-ranking — and Shift+click, which never
// travels, keeps meaning "add to the selection" exactly as before.

pcb::DragPlan CanvasWidget::dragPlanFor(const Vec2d& from, const Vec2d& to) const
{
    if (!m_doc)
        return {};
    const double tol = pickTolerance();
    switch (m_drag.kind) {
    case pcb::DragKind::Component:
        return pcb::planComponentDrag(*m_doc, m_drag.target.ref, from, to);
    case pcb::DragKind::Segment:
        return pcb::planSegmentDrag(*m_doc, m_drag.target.id, from, to, tol);
    case pcb::DragKind::Endpoint:
        return pcb::planEndpointDrag(*m_doc, m_drag.target.id, from, to, tol);
    case pcb::DragKind::None:
        break;
    }
    return {};
}

sch::SheetDragPlan CanvasWidget::schDragPlanFor(const Vec2d& from, const Vec2d& to) const
{
    if (!m_doc || !m_drag.sheet)
        return {};
    // PURE and CONST: the destination is already snapped (snapQuery before the
    // grid, in updateObjectDrag). The plan the preview paints is the SAME object
    // the release writes — never two truths.
    return sch::planSheetDrag(*m_doc, m_drag.schTarget, from, to);
}

bool CanvasWidget::beginObjectDrag(const Vec2d& world, const QPointF& px, bool stretch)
{
    if (!m_doc || m_readOnly)
        return false;
    m_drag = ObjectDrag{};
    // The canvas chooses the module by the document's SIDE, not by what the
    // click happens to hit: a sheet uses sch/Drag.h, a board keeps pcb/Drag.h
    // byte for byte (its proofs, scripts/pcb-drag-proof.sh, stay green).
    const bool sheet = pcb::sideOf(*m_doc) == pcb::DocSide::Sheet;
    if (sheet) {
        const sch::SheetDragTarget t = sch::sheetDragTargetAt(*m_doc, world, pickTolerance());
        if (t.kind == sch::SheetDragKind::None)
            return false; // nothing draggable here: the press is a selection click
        m_drag.sheet = true;
        m_drag.schTarget = t;
    } else {
        const pcb::DragTarget t =
            pcb::dragTargetAt(*m_doc, world, pickTolerance(),
                              stretch ? pcb::DragIntent::StretchEnd : pcb::DragIntent::Select);
        if (t.kind == pcb::DragKind::None)
            return false; // nothing draggable here: the press is a selection click
        m_drag.kind = t.kind;
        m_drag.target = t;
    }
    m_drag.active = true;
    m_drag.from = world;
    m_drag.to = world;
    m_drag.pressPx = px;
    return true;
}

void CanvasWidget::updateObjectDrag()
{
    if (!m_drag.active || !m_doc)
        return;
    // Object snap pulls the POINTER onto a pad/via/end before the translation is
    // measured; the grid then quantises the TRANSLATION, not the object's own
    // coordinates, so a part keeps its sub-grid offset and a route keeps its
    // joints where the grid put them (the same rule PCBDRAG GRID applies).
    Vec2d to = m_camera.screenToWorld(m_cursorPx);
    if (m_snapSettings.enabled) {
        const auto snap =
            snapQuery(*m_doc, to, m_camera.pixelsToWorld(10.0), m_snapSettings, std::nullopt);
        if (snap)
            to = snap->point;
    }
    Vec2d delta = to - m_drag.from;
    if (m_gridSnap && m_gridSpacing > 0.0) {
        delta.x = std::round(delta.x / m_gridSpacing) * m_gridSpacing;
        delta.y = std::round(delta.y / m_gridSpacing) * m_gridSpacing;
    }
    m_drag.to = m_drag.from + delta;
    m_drag.delta = delta;
    if (!m_drag.moved && (m_cursorPx - m_drag.pressPx).manhattanLength() >= 4.0)
        m_drag.moved = true;
    if (m_drag.moved) {
        if (m_drag.sheet) {
            // The sheet's plan is PURE: it computes the items AND the wiring
            // verdict on a virtual ConductorSet. No ratsnest timer (that is a
            // board instrument); the plan itself carries the named refusal.
            m_drag.schPlan = schDragPlanFor(m_drag.from, m_drag.to);
        } else {
            m_drag.plan = dragPlanFor(m_drag.from, m_drag.to);
            // PCB-UX1 — the ratsnest follows the hand, on the PAUSE and not on the
            // pixel: each move restarts the timer, so what pays for a refresh is the
            // moment the pointer holds still (kRatsnestPauseMs), which is also the
            // moment the eye reads the lines.
            if (m_drag.plan.ok && !m_drag.plan.items.empty()) {
                if (!m_ratsnestTimer) {
                    m_ratsnestTimer = new QTimer(this);
                    m_ratsnestTimer->setSingleShot(true);
                    connect(m_ratsnestTimer, &QTimer::timeout, this,
                            [this] { refreshDragRatsnest(); });
                }
                m_ratsnestTimer->start(kRatsnestPauseMs);
            }
        }
    }
}

void CanvasWidget::finishObjectDrag(bool commit)
{
    if (!m_drag.active)
        return;
    const ObjectDrag d = m_drag;
    m_drag = ObjectDrag{};
    // A SHEET has its own rule and its own report; the board path below is left
    // byte for byte untouched (scripts/pcb-drag-proof.sh stays its judge).
    if (d.sheet) {
        finishSchDrag(d, commit);
        return;
    }
    // PCB-UX1 — the preview dies with the gesture, whether it was written or
    // dropped: what stays on screen must be the board as it IS.
    dropDragRatsnest();
    if (!commit || !m_doc) {
        update();
        return;
    }
    // PCB-UX2 — a REFUSED gesture publishes itself too: what it was, what it meant
    // to move, and the named reason nothing was written. `transactions: 0` is the
    // card's "jamais un demi-geste" in machine-readable form.
    const auto refusedJson = [&d](const QString& why) {
        QJsonObject o;
        o[QStringLiteral("kind")] = QLatin1String(pcb::dragKindName(d.kind));
        o[QStringLiteral("object")] = d.target.object;
        o[QStringLiteral("net")] = d.target.net;
        o[QStringLiteral("layer")] = d.target.layer;
        o[QStringLiteral("from")] = QJsonArray{d.from.x, d.from.y};
        o[QStringLiteral("to")] = QJsonArray{d.to.x, d.to.y};
        o[QStringLiteral("deltaMm")] = QJsonArray{d.delta.x, d.delta.y};
        o[QStringLiteral("refused")] = true;
        o[QStringLiteral("error")] = why;
        o[QStringLiteral("entities")] = 0;
        o[QStringLiteral("followed")] = 0;
        o[QStringLiteral("transactions")] = 0;
        return o;
    };
    if (!d.plan.ok) {
        // A refused drag writes NOTHING and says why — the card's named refusal.
        // `query ui` carries it too: a refusal is a result, not a silence, and a
        // harness has to be able to read it without scraping a screenshot.
        m_lastDrag = refusedJson(d.plan.error);
        if (m_processor)
            m_processor->ctx().info(QStringLiteral("DRAG %1: %2")
                                        .arg(QLatin1String(pcb::dragKindName(d.kind)),
                                             d.plan.error));
        emit interaction();
        update();
        return;
    }
    const pcb::DragOutcome out = pcb::performDrag(*m_doc, d.plan);
    const pcb::DragPlan& w = out.plan;
    if (!w.ok) {
        m_lastDrag = refusedJson(w.error);
        m_lastDrag[QStringLiteral("kind")] = QLatin1String(pcb::dragKindName(w.kind));
        m_lastDrag[QStringLiteral("net")] = w.net;
        m_lastDrag[QStringLiteral("join")] = QJsonObject{
            {QStringLiteral("ran"), out.join.ran},
            {QStringLiteral("net"), out.join.net},
            {QStringLiteral("islandsBefore"), out.join.islandsBefore},
            {QStringLiteral("islandsAfter"), out.join.islandsAfter},
            {QStringLiteral("edgesBefore"), out.join.edgesBefore},
            {QStringLiteral("edgesAfter"), out.join.edgesAfter},
            {QStringLiteral("refused"), out.join.refused},
        };
        m_lastDrag[QStringLiteral("anchors")] = QJsonArray::fromStringList(w.anchors);
        if (m_processor)
            m_processor->ctx().info(
                QStringLiteral("DRAG %1: %2").arg(QLatin1String(pcb::dragKindName(d.kind)), w.error));
        emit interaction();
        update();
        return;
    }
    // What `query ui` publishes under "lastDrag": the object, the geometry, the
    // ONE transaction it took, and the design-rule verdict around it.
    m_lastDrag = QJsonObject{};
    m_lastDrag[QStringLiteral("kind")] = QLatin1String(pcb::dragKindName(w.kind));
    m_lastDrag[QStringLiteral("object")] = w.object;
    m_lastDrag[QStringLiteral("ref")] = w.ref;
    m_lastDrag[QStringLiteral("net")] = w.net;
    m_lastDrag[QStringLiteral("layer")] = w.layer;
    m_lastDrag[QStringLiteral("from")] = QJsonArray{w.from.x, w.from.y};
    m_lastDrag[QStringLiteral("to")] = QJsonArray{w.to.x, w.to.y};
    m_lastDrag[QStringLiteral("deltaMm")] = QJsonArray{w.delta.x, w.delta.y};
    m_lastDrag[QStringLiteral("entities")] = w.entities;
    m_lastDrag[QStringLiteral("followed")] = w.dragged;
    m_lastDrag[QStringLiteral("gridSnap")] = m_gridSnap;
    m_lastDrag[QStringLiteral("snapMm")] = m_gridSpacing;
    m_lastDrag[QStringLiteral("transactions")] = 1;
    m_lastDrag[QStringLiteral("undo")] = QStringLiteral("PCBDRAG");
    m_lastDrag[QStringLiteral("notes")] = QJsonArray::fromStringList(w.notes);
    // PCB-UX2 — what the stretch could not carry, and whether the net it stretches
    // is still ONE island. A harness reads both: the anchors name the refusal, the
    // join numbers prove the copper did not come apart.
    m_lastDrag[QStringLiteral("anchors")] = QJsonArray::fromStringList(w.anchors);
    m_lastDrag[QStringLiteral("join")] = QJsonObject{
        {QStringLiteral("ran"), out.join.ran},
        {QStringLiteral("net"), out.join.net},
        {QStringLiteral("islandsBefore"), out.join.islandsBefore},
        {QStringLiteral("islandsAfter"), out.join.islandsAfter},
        {QStringLiteral("edgesBefore"), out.join.edgesBefore},
        {QStringLiteral("edgesAfter"), out.join.edgesAfter},
        {QStringLiteral("refused"), out.join.refused},
    };
    m_lastDrag[QStringLiteral("drc")] = QJsonObject{
        {QStringLiteral("ran"), out.hasDesign},
        {QStringLiteral("before"), out.violationsBefore},
        {QStringLiteral("after"), out.violationsAfter},
        {QStringLiteral("named"), QJsonArray::fromStringList(out.namedAfter)},
        {QStringLiteral("notListed"), out.notListedAfter},
    };
    if (m_processor) {
        m_processor->ctx().info(
            QStringLiteral("DRAG %1 %2: (%3, %4) → (%5, %6), delta (%7, %8); %9 entit(ies) "
                           "moved, %10 followed — one undo restores the board")
                .arg(QLatin1String(pcb::dragKindName(w.kind)),
                     w.object,
                     QString::number(w.from.x, 'f', 3),
                     QString::number(w.from.y, 'f', 3),
                     QString::number(w.to.x, 'f', 3),
                     QString::number(w.to.y, 'f', 3),
                     QString::number(w.delta.x, 'f', 3),
                     QString::number(w.delta.y, 'f', 3),
                     QString::number(w.entities),
                     QString::number(w.dragged)));
        for (const QString& note : w.notes)
            m_processor->ctx().info(QStringLiteral("  %1").arg(note));
        if (out.hasDesign) {
            if (out.violationsAfter == 0) {
                m_processor->ctx().info(
                    QStringLiteral("  PCBDRC: 0 violation(s) after the drag (%1 before) — "
                                   "nothing was introduced")
                        .arg(out.violationsBefore));
            } else {
                m_processor->ctx().info(QStringLiteral("  PCBDRC: %1 violation(s) after the drag "
                                                       "(%2 before) — named:")
                                            .arg(out.violationsAfter)
                                            .arg(out.violationsBefore));
                for (const QString& named : out.namedAfter)
                    m_processor->ctx().info(QStringLiteral("    %1").arg(named));
                if (out.notListedAfter > 0)
                    m_processor->ctx().info(
                        QStringLiteral("    … %1 more (run PCBDRC for the full report)")
                            .arg(out.notListedAfter));
            }
        }
    }
    markDocumentDirty();
    emit interaction();
}

// ------------------------------------------------------------ SCHEMA gesture
// The release writes EXACTLY the plan the preview painted, inside ONE
// transaction opened here (one drag = one Ctrl+Z). A refused plan writes
// nothing and publishes itself with its named reason, so `query ui` can prove
// "jamais un demi-geste" without scraping a screenshot.
void CanvasWidget::finishSchDrag(const ObjectDrag& d, bool commit)
{
    if (!commit || !m_doc) {
        update();
        return;
    }
    const sch::SheetDragPlan& plan = d.schPlan;
    const auto refusedJson = [&d, &plan]() {
        QJsonObject o;
        o[QStringLiteral("kind")] = QLatin1String(sch::sheetDragKindName(d.schTarget.kind));
        o[QStringLiteral("target")] = d.schTarget.object;
        o[QStringLiteral("delta")] = QJsonArray{d.delta.x, d.delta.y};
        o[QStringLiteral("from")] = QJsonArray{d.from.x, d.from.y};
        o[QStringLiteral("to")] = QJsonArray{d.to.x, d.to.y};
        o[QStringLiteral("refused")] = true;
        o[QStringLiteral("error")] = plan.error;
        o[QStringLiteral("changedPins")] = QJsonArray::fromStringList(plan.changedPins);
        o[QStringLiteral("entities")] = 0;
        o[QStringLiteral("transactions")] = 0;
        return o;
    };
    if (!plan.ok) {
        m_lastSchDrag = refusedJson();
        if (m_processor)
            m_processor->ctx().info(QStringLiteral("SCHDRAG %1: %2")
                                       .arg(QLatin1String(sch::sheetDragKindName(
                                                d.schTarget.kind)),
                                            plan.error));
        emit interaction();
        update();
        return;
    }
    sch::SheetDragPlan written;
    {
        TransactionScope tx(*m_doc, QStringLiteral("SCHDRAG"));
        if (!sch::applySheetDrag(*m_doc, plan, &written))
            tx.rollback();
        else
            tx.commit();
    }
    if (!written.ok) {
        m_lastSchDrag = refusedJson();
        m_lastSchDrag[QStringLiteral("error")] = written.error;
        emit interaction();
        update();
        return;
    }
    // The report the headless proof reads: what moved, by how much, that ONE
    // transaction did it, and that nothing was refused.
    m_lastSchDrag = QJsonObject{};
    m_lastSchDrag[QStringLiteral("kind")] =
        QLatin1String(sch::sheetDragKindName(d.schTarget.kind));
    m_lastSchDrag[QStringLiteral("target")] = written.object;
    m_lastSchDrag[QStringLiteral("ref")] = written.ref;
    m_lastSchDrag[QStringLiteral("from")] = QJsonArray{written.from.x, written.from.y};
    m_lastSchDrag[QStringLiteral("to")] = QJsonArray{written.to.x, written.to.y};
    m_lastSchDrag[QStringLiteral("delta")] = QJsonArray{written.delta.x, written.delta.y};
    m_lastSchDrag[QStringLiteral("refused")] = false;
    m_lastSchDrag[QStringLiteral("entities")] = written.entities;
    m_lastSchDrag[QStringLiteral("followed")] = written.followed;
    m_lastSchDrag[QStringLiteral("wiring")] = written.signature;
    m_lastSchDrag[QStringLiteral("transactions")] = 1;
    m_lastSchDrag[QStringLiteral("undo")] = QStringLiteral("SCHDRAG");
    m_lastSchDrag[QStringLiteral("gridSnap")] = m_gridSnap;
    m_lastSchDrag[QStringLiteral("snapMm")] = m_gridSpacing;
    if (m_processor) {
        m_processor->ctx().info(
            QStringLiteral("SCHDRAG %1 %2: (%3, %4) → (%5, %6), delta (%7, %8); %9 "
                           "entit(ies) moved, %10 wire(s) followed — one undo restores "
                           "the sheet (%11)")
                .arg(QLatin1String(sch::sheetDragKindName(d.schTarget.kind)), written.object,
                     QString::number(written.from.x, 'f', 3),
                     QString::number(written.from.y, 'f', 3),
                     QString::number(written.to.x, 'f', 3),
                     QString::number(written.to.y, 'f', 3),
                     QString::number(written.delta.x, 'f', 3),
                     QString::number(written.delta.y, 'f', 3),
                     QString::number(written.entities), QString::number(written.followed),
                     written.signature));
        for (const QString& note : written.notes)
            m_processor->ctx().info(QStringLiteral("  %1").arg(note));
    }
    markDocumentDirty();
    emit interaction();
}

// The gesture IN PROGRESS: what is grabbed, the plan the preview paints, and
// the transaction state (open = false: nothing is written until release).
QJsonObject CanvasWidget::schDragJson() const
{
    QJsonObject o;
    o[QStringLiteral("active")] = m_drag.active && m_drag.sheet;
    o[QStringLiteral("moved")] = m_drag.moved && m_drag.sheet;
    o[QStringLiteral("kind")] = QLatin1String(sch::sheetDragKindName(m_drag.schTarget.kind));
    o[QStringLiteral("target")] = m_drag.schTarget.object;
    o[QStringLiteral("ref")] = m_drag.schTarget.ref;
    o[QStringLiteral("from")] = QJsonArray{m_drag.from.x, m_drag.from.y};
    o[QStringLiteral("to")] = QJsonArray{m_drag.to.x, m_drag.to.y};
    o[QStringLiteral("delta")] = QJsonArray{m_drag.delta.x, m_drag.delta.y};
    const sch::SheetDragPlan& plan = m_drag.schPlan;
    o[QStringLiteral("preview")] = QJsonObject{
        {QStringLiteral("ok"), plan.ok},
        {QStringLiteral("entities"), plan.entities},
        {QStringLiteral("followed"), plan.followed},
        {QStringLiteral("refused"), plan.wiringRefused},
        {QStringLiteral("error"), plan.error},
    };
    o[QStringLiteral("transaction")] = QJsonObject{
        {QStringLiteral("open"), m_doc && m_doc->inTransaction()},
        {QStringLiteral("commitsOnRelease"), m_drag.active && m_drag.moved && plan.ok},
        {QStringLiteral("undo"), QStringLiteral("SCHDRAG")},
    };
    return o;
}

QJsonObject CanvasWidget::dragJson() const
{
    QJsonObject o;
    o[QStringLiteral("active")] = m_drag.active;
    o[QStringLiteral("moved")] = m_drag.moved;
    o[QStringLiteral("kind")] = QLatin1String(pcb::dragKindName(m_drag.kind));
    o[QStringLiteral("object")] = m_drag.target.object;
    o[QStringLiteral("ref")] = m_drag.target.ref;
    o[QStringLiteral("net")] = m_drag.target.net;
    o[QStringLiteral("layer")] = m_drag.target.layer;
    o[QStringLiteral("anchor")] = QJsonArray{m_drag.target.anchor.x, m_drag.target.anchor.y};
    o[QStringLiteral("from")] = QJsonArray{m_drag.from.x, m_drag.from.y};
    o[QStringLiteral("to")] = QJsonArray{m_drag.to.x, m_drag.to.y};
    o[QStringLiteral("deltaMm")] = QJsonArray{m_drag.delta.x, m_drag.delta.y};
    o[QStringLiteral("gridSnap")] = m_gridSnap;
    o[QStringLiteral("snapMm")] = m_gridSpacing;
    // PCB-20 — the claim the armed gesture is NOT moving, when a press sits on two
    // of them (a track end inside a pad). A proof reads it to show the arbitration
    // was NAMED rather than silent; a hand reads the same sentence in the bar.
    o[QStringLiteral("stretch")] = m_drag.target.stretch.valid()
                                       ? QJsonObject{
                                             {QStringLiteral("net"), m_drag.target.stretch.net},
                                             {QStringLiteral("layer"), m_drag.target.stretch.layer},
                                             {QStringLiteral("node"),
                                              QJsonArray{m_drag.target.stretch.node.x,
                                                         m_drag.target.stretch.node.y}},
                                             {QStringLiteral("atStart"),
                                              m_drag.target.stretch.atStart},
                                         }
                                       : QJsonObject{};
    // The preview: what the release WOULD write, and the rule's verdict on it.
    o[QStringLiteral("preview")] = QJsonObject{
        {QStringLiteral("ok"), m_drag.plan.ok},
        {QStringLiteral("entities"), m_drag.plan.entities},
        {QStringLiteral("followed"), m_drag.plan.dragged},
        {QStringLiteral("error"), m_drag.plan.error},
    };
    // The transaction, stated instead of implied: the preview is NOT a mutation,
    // so nothing is open yet; the release is one transaction and one UNDO. A
    // proof reads both fields, never one of them alone.
    o[QStringLiteral("transaction")] = QJsonObject{
        {QStringLiteral("open"), m_doc && m_doc->inTransaction()},
        {QStringLiteral("commitsOnRelease"), m_drag.active && m_drag.moved && m_drag.plan.ok},
        {QStringLiteral("undo"), QStringLiteral("PCBDRAG")},
    };
    return o;
}

void CanvasWidget::drawDragPreview(QPainter& p) const
{
    if (!m_drag.active || !m_drag.moved || !m_doc)
        return;
    if (m_drag.sheet) {
        drawSchDragPreview(p);
        return;
    }
    const pcb::DragPlan& plan = m_drag.plan;
    const QColor colour = plan.ok ? kPreview : kRefused;
    // A refused plan carries no items (it stops before writing them), so the
    // refusal is drawn on what was GRABBED, moved by the pointer: the hand still
    // sees what it would have moved.
    std::vector<pcb::DragItem> items = plan.items;
    if (items.empty()) {
        if (m_drag.kind == pcb::DragKind::Component) {
            const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(*m_doc);
            if (const pcb::BoardComponent* c = pcb::findComponent(comps, m_drag.target.ref))
                for (const EntityId id : c->entities)
                    items.push_back(pcb::DragItem{id, {}});
        } else {
            items.push_back(pcb::DragItem{m_drag.target.id, {}});
        }
    }
    RenderContext gc;
    gc.chordTolerance = m_camera.pixelsToWorld(0.5);
    gc.pixelSize = m_camera.pixelsToWorld(1.0);
    gc.doc = m_doc;
    for (const pcb::DragItem& item : items) {
        const Entity* e = m_doc->entity(item.id);
        if (!e)
            continue;
        auto ghost = e->clone();
        if (item.polyline.empty()) {
            ghost->transform(Xform2d::translation(m_drag.delta));
        } else if (auto* poly = dynamic_cast<PolylineEntity*>(ghost.get())) {
            std::vector<PolyVertex> verts = poly->vertices();
            if (verts.size() == item.polyline.size()) {
                for (size_t i = 0; i < verts.size(); ++i)
                    verts[i].pos = item.polyline[i];
                poly->setVertices(std::move(verts));
            }
        }
        PrimitiveList gl;
        ghost->buildPrimitives(gc, gl);
        drawPrimitives(p, gl, colour);
    }
}

// The SCHEMA ghost: the pure plan's items, painted where the release WILL put
// them. Same rule, same item list — the preview and the result cannot differ.
// A refused plan carries no items, so what was GRABBED is drawn moved by the
// pointer in the alert colour (the hand sees the refusal before letting go).
void CanvasWidget::drawSchDragPreview(QPainter& p) const
{
    const sch::SheetDragPlan& plan = m_drag.schPlan;
    const QColor colour = plan.ok ? kPreview : kRefused;
    std::vector<sch::SheetDragItem> items = plan.items;
    if (items.empty()) {
        // Nothing was written by the plan: show the grabbed object anyway.
        items.push_back(sch::SheetDragItem{m_drag.schTarget.id, {}});
    }
    RenderContext gc;
    gc.chordTolerance = m_camera.pixelsToWorld(0.5);
    gc.pixelSize = m_camera.pixelsToWorld(1.0);
    gc.doc = m_doc;
    for (const sch::SheetDragItem& item : items) {
        const Entity* e = m_doc->entity(item.id);
        if (!e)
            continue;
        auto ghost = e->clone();
        if (item.polyline.empty()) {
            ghost->transform(Xform2d::translation(m_drag.delta));
        } else if (auto* poly = dynamic_cast<PolylineEntity*>(ghost.get())) {
            std::vector<PolyVertex> verts = poly->vertices();
            if (verts.size() == item.polyline.size()) {
                for (size_t i = 0; i < verts.size(); ++i)
                    verts[i].pos = item.polyline[i];
                poly->setVertices(std::move(verts));
            }
        }
        PrimitiveList gl;
        ghost->buildPrimitives(gc, gl);
        drawPrimitives(p, gl, colour);
    }
}

bool CanvasWidget::simulateDrag(const Vec2d& from, const Vec2d& to, bool snapGrid)
{
    if (!m_doc)
        return false;
    const QPointF fromPx = m_camera.worldToScreen(from);
    if (!beginObjectDrag(from, fromPx))
        return false;
    // The gesture, step by step: the same three calls a hand produces, with the
    // pointer placed by world coordinates instead of by a mouse.
    const bool savedGrid = m_gridSnap;
    m_gridSnap = snapGrid;
    m_cursorPx = m_camera.worldToScreen(to);
    updateObjectDrag();
    finishObjectDrag(true);
    m_gridSnap = savedGrid;
    return true;
}

void CanvasWidget::markDocumentDirty()
{
    m_staticDirty = true;
    m_ratsnestDirty = true; // the ratsnest is a function of the entities
    update();
}

void CanvasWidget::setRatsnestVisible(bool on)
{
    if (m_ratsnestVisible == on)
        return;
    m_ratsnestVisible = on;
    update();
}

void CanvasWidget::setHighlightedNet(const QString& net)
{
    if (m_highlightNet == net)
        return;
    m_highlightNet = net;
    update(); // the extinction of the other nets is a repaint, not a rebuild
}

// PCB-UX1 — the committed report, brought up to date. The cache recomputes only
// the nets whose copper changed, which is what makes "the ratsnest is current
// after a gesture" affordable: a full recompute is 38 ms on S5M0PCBA1 and 145 ms
// on W0010P_V0 (measured in release, docs/DEVLOG.md), a per-net refresh of the
// two or three nets a moved part touches is one to two orders of magnitude less.
const pcb::RatsnestReport& CanvasWidget::ratsnest()
{
    if (!m_doc)
        return m_emptyRatsnest;
    if (m_ratsnestDirty || !m_ratsnestCache.built()) {
        m_ratsnestCache.update(*m_doc);
        m_ratsnestDirty = false;
    }
    return m_ratsnestCache.report();
}

// What the canvas PAINTS: the preview of a pending placement while the hand is
// moving a part, the committed answer otherwise. One function, so the picture and
// `query ui` cannot be two opinions about which one is on screen.
const pcb::RatsnestReport& CanvasWidget::shownRatsnest()
{
    if (m_previewValid && m_drag.active && m_drag.moved && m_drag.plan.ok
        && !m_drag.plan.items.empty())
        return m_previewRatsnest;
    return ratsnest();
}

// The preview: the plan the release WILL write, turned into the geometry the
// ratsnest is measured on. A translation carries every entity of the plan; a
// track whose shape changes carries its new ring (pcb::DragItem says which).
void CanvasWidget::refreshDragRatsnest()
{
    if (!m_doc || !m_drag.active || !m_drag.moved || !m_drag.plan.ok
        || m_drag.plan.items.empty())
        return;
    std::vector<pcb::RatsnestMove> moves;
    moves.reserve(m_drag.plan.items.size());
    for (const pcb::DragItem& item : m_drag.plan.items) {
        pcb::RatsnestMove m;
        m.id = item.id;
        m.polyline = item.polyline;
        if (m.polyline.empty())
            m.delta = m_drag.plan.delta;
        moves.push_back(std::move(m));
    }
    m_previewRatsnest = m_ratsnestCache.preview(*m_doc, moves);
    m_previewValid = true;
    update(); // the pending answer is on screen now, not at the next click
}

void CanvasWidget::dropDragRatsnest()
{
    if (m_ratsnestTimer)
        m_ratsnestTimer->stop();
    if (!m_previewValid && m_previewRatsnest.edges == 0)
        return;
    m_previewValid = false;
    m_previewRatsnest = pcb::RatsnestReport{};
    update();
}

QJsonObject CanvasWidget::ratsnestJson()
{
    const pcb::RatsnestReport& rep = shownRatsnest();
    QJsonObject o;
    o[QStringLiteral("visible")] = m_ratsnestVisible;
    o[QStringLiteral("preview")] = m_previewValid && m_drag.active;
    o[QStringLiteral("edges")] = rep.edges;
    o[QStringLiteral("nets")] = rep.nets;
    o[QStringLiteral("incomplete")] = rep.incompleteNets;
    o[QStringLiteral("digest")] = rep.digest;
    // The cost of the last refresh — the number the "live" claim rests on.
    o[QStringLiteral("micros")] = double(m_ratsnestCache.lastUpdateMicros);
    o[QStringLiteral("collectMicros")] = double(m_ratsnestCache.lastCollectMicros);
    o[QStringLiteral("netsRecomputed")] = m_ratsnestCache.lastNetsRecomputed;
    o[QStringLiteral("netsTotal")] = m_ratsnestCache.lastNetsTotal;
    o[QStringLiteral("objects")] = m_ratsnestCache.lastObjects;
    o[QStringLiteral("rescan")] = m_ratsnestCache.lastRescan;
    o[QStringLiteral("pending")] = m_drag.active && m_drag.moved && m_drag.plan.ok
                                   && !m_drag.plan.items.empty();
    o[QStringLiteral("pauseMs")] = kRatsnestPauseMs;
    return o;
}

// PCB-A1 — the edges the board still misses, over the copper.
//
// Thin, cosmetic (1 px at any zoom), one colour per net from a hash of its name,
// and NEVER part of the static layer: the ratsnest changes with the route in
// progress, and an entity-less line must never be pickable — it is not an entity,
// so `hittest::pick` cannot return it, and this is the only reason the click
// rule needs no special case.
//
// E5: when a net is highlighted, its connections stay and every other net's
// edges are dropped — the same "the highlighted net takes the stage" rule the
// selection follows.
void CanvasWidget::drawRatsnest(QPainter& painter)
{
    if (!m_ratsnestVisible || !m_doc)
        return;
    drawRatsnestReport(painter, shownRatsnest());
}

void CanvasWidget::drawRatsnestReport(QPainter& painter, const pcb::RatsnestReport& rep)
{
    if (rep.edges == 0)
        return;

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    for (const pcb::RatsnestNet& n : rep.netsDetail) {
        if (!m_highlightNet.isEmpty() && n.name != m_highlightNet)
            continue;
        if (n.edgesDetail.empty())
            continue;
        const QColor colour = QColor::fromRgb(pcb::ratsnestColor(n.name));
        // A dark halo under the coloured line: a 1 px hue on red copper is
        // invisible at board scale, and the halo keeps it readable without
        // thickening it into something that looks like a track.
        QPen halo(QColor(15, 6, 12, 200), 3.0);
        halo.setCosmetic(true);
        QPen pen(colour, 1.0);
        pen.setCosmetic(true);
        std::vector<QPainterPath> paths;
        paths.reserve(n.edgesDetail.size());
        for (const pcb::RatsnestEdge& e : n.edgesDetail) {
            QPainterPath path(m_camera.worldToScreen(e.a.pos));
            path.lineTo(m_camera.worldToScreen(e.b.pos));
            paths.push_back(std::move(path));
        }
        painter.setPen(halo);
        for (const QPainterPath& p : paths)
            painter.drawPath(p);
        painter.setPen(pen);
        for (const QPainterPath& p : paths)
            painter.drawPath(p);
    }
    painter.restore();
}

void CanvasWidget::zoomExtents()
{
    if (!m_doc)
        return;
    m_camera.setViewport(size());
    m_camera.zoomExtents(m_doc->extents());
    markDocumentDirty();
}

void CanvasWidget::zoomWindow(const BBox2d& box)
{
    if (!box.isValid())
        return;
    m_camera.setViewport(size());
    m_camera.zoomExtents(box); // same fit math, caller-provided box
    markDocumentDirty();
}

void CanvasWidget::setMirroredX(bool on)
{
    if (m_camera.mirroredX() == on)
        return;
    m_camera.setMirroredX(on);
    markDocumentDirty();
}

void CanvasWidget::setGridSpacingMm(double mm)
{
    if (!(mm >= 0.001 && mm <= 1000.0))
        return;
    if (qFuzzyCompare(m_gridSpacing, mm))
        return;
    m_gridSpacing = mm;
    markDocumentDirty(); // the grid is painted into the static layer
}

bool CanvasWidget::setObjectKindVisible(const QString& kind, bool on)
{
    const QString token = QString::fromLatin1(
        pcb::kindToken(pcb::kindFromToken(kind)));
    if (token.isEmpty())
        return false; // not one of the five families
    const bool changed = on ? m_hiddenKinds.erase(token) > 0
                            : m_hiddenKinds.insert(token).second;
    if (changed)
        markDocumentDirty();
    return true;
}

bool CanvasWidget::objectKindVisible(const QString& kind) const
{
    const QString token = QString::fromLatin1(
        pcb::kindToken(pcb::kindFromToken(kind)));
    if (token.isEmpty())
        return true; // no family = always visible
    return m_hiddenKinds.find(token) == m_hiddenKinds.end();
}

bool CanvasWidget::kindHidden(const Entity& e) const
{
    if (m_hiddenKinds.empty())
        return false;
    const QString role = e.extra().value(QLatin1String("pcb.role")).toString();
    if (role.isEmpty())
        return false;
    const pcb::ObjKind kind = pcb::kindOfRole(role);
    if (kind == pcb::ObjKind::None)
        return false; // unclassified: hiding a family never loses it
    return m_hiddenKinds.find(QString::fromLatin1(pcb::kindToken(kind))) !=
           m_hiddenKinds.end();
}

bool CanvasWidget::entityHidden(EntityId id) const
{
    if (m_hiddenKinds.empty())
        return false;
    const Entity* e = m_doc ? m_doc->entity(id) : nullptr;
    return e && kindHidden(*e);
}

QJsonObject CanvasWidget::renderStatsJson()
{
    QElapsedTimer timer;
    timer.start();
    rebuildStaticLayer(); // the exact work a zoom / visibility toggle costs
    m_lastRebuildMs = double(timer.nsecsElapsed()) / 1e6;

    QJsonArray hidden;
    for (const QString& k : m_hiddenKinds)
        hidden.append(k);
    QJsonObject out;
    out.insert(QStringLiteral("renderMs"), m_lastRebuildMs);
    out.insert(QStringLiteral("objects"), m_lastPainted);
    out.insert(QStringLiteral("scale"), m_camera.scale());
    out.insert(QStringLiteral("gridMm"), m_gridSpacing);
    out.insert(QStringLiteral("hiddenTypes"), hidden);
    out.insert(QStringLiteral("layerCount"),
               qint64(m_doc ? m_doc->layers().size() : 0));
    out.insert(QStringLiteral("widget"),
               QJsonObject{{QStringLiteral("w"), width()},
                           {QStringLiteral("h"), height()}});
    return out;
}

void CanvasWidget::setSketchReference(std::vector<std::vector<Vec2d>> loops)
{
    m_sketchRef = std::move(loops);
    BBox2d box;
    for (const std::vector<Vec2d>& loop : m_sketchRef)
        for (const Vec2d& v : loop)
            box.expand(v);
    if (box.isValid())
        zoomWindow(box.inflated(std::max(box.width(), box.height()) * 0.15));
    update();
}

void CanvasWidget::setSketchIsolation(bool on)
{
    if (m_sketchIsolate == on)
        return;
    m_sketchIsolate = on;
    markDocumentDirty(); // the isolation filter lives in paintDocument
}

void CanvasWidget::drawGrid(QPainter& painter) const
{
    const double pxPerMinor = m_gridSpacing * m_camera.scale();
    if (pxPerMinor < 5.0)
        return; // too dense — draw nothing rather than noise

    // Normalized world window (the mirrored view swaps left/right).
    const Vec2d corner1 = m_camera.screenToWorld({0, 0});
    const Vec2d corner2 = m_camera.screenToWorld({double(width()), double(height())});
    const BBox2d win(corner1, corner2);
    const Vec2d topLeft{win.min.x, win.max.y};
    const Vec2d bottomRight{win.max.x, win.min.y};
    const double x0 = std::floor(topLeft.x / m_gridSpacing) * m_gridSpacing;
    const double y0 = std::floor(bottomRight.y / m_gridSpacing) * m_gridSpacing;

    for (double x = x0; x <= bottomRight.x; x += m_gridSpacing) {
        const bool major = nearZero(std::fmod(std::round(x / m_gridSpacing), 10.0));
        painter.setPen(QPen(nearZero(x) ? kAxis : (major ? kGridMajor : kGridMinor), 0));
        const double sx = m_camera.worldToScreen({x, 0}).x();
        painter.drawLine(QPointF(sx, 0), QPointF(sx, height()));
    }
    for (double y = y0; y <= topLeft.y; y += m_gridSpacing) {
        const bool major = nearZero(std::fmod(std::round(y / m_gridSpacing), 10.0));
        painter.setPen(QPen(nearZero(y) ? kAxis : (major ? kGridMajor : kGridMinor), 0));
        const double sy = m_camera.worldToScreen({0, y}).y();
        painter.drawLine(QPointF(0, sy), QPointF(width(), sy));
    }
}

void CanvasWidget::rebuildStaticLayer()
{
    m_staticLayer = QPixmap(size() * devicePixelRatioF());
    m_staticLayer.setDevicePixelRatio(devicePixelRatioF());
    m_staticLayer.fill(kBackground);
    m_lastPainted = 0;
    if (!m_doc)
        return;

    QPainter painter(&m_staticLayer);

    if (m_gridSnap)
        drawGrid(painter);

    paintDocument(painter);
    m_staticDirty = false;
}

QJsonObject CanvasWidget::viewMapJson() const
{
    // The camera holds center/scale; the widget holds the rect, and the widget's
    // place on the screen is the toplevel's. Under Xvfb (no window manager) that
    // is the root position, which is exactly what an X11 driver addresses.
    const QPoint origin = mapToGlobal(QPoint(0, 0));
    QJsonObject canvas;
    canvas.insert(QStringLiteral("x"), origin.x());
    canvas.insert(QStringLiteral("y"), origin.y());
    canvas.insert(QStringLiteral("w"), width());
    canvas.insert(QStringLiteral("h"), height());
    QJsonObject center;
    center.insert(QStringLiteral("x"), m_camera.center().x);
    center.insert(QStringLiteral("y"), m_camera.center().y);
    QJsonObject out;
    out.insert(QStringLiteral("canvas"), canvas);
    out.insert(QStringLiteral("center"), center);
    out.insert(QStringLiteral("pixels_per_mm"), m_camera.scale());
    out.insert(QStringLiteral("mirror_x"), m_camera.mirroredX());
    return out;
}

QImage CanvasWidget::contentImage()
{
    m_camera.setViewport(size());
    QImage image(size() * devicePixelRatioF(),
                 QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(devicePixelRatioF());
    image.fill(kBackground);
    if (m_doc) {
        QPainter painter(&image);
        paintDocument(painter);
    }
    return image;
}

void CanvasWidget::paintDocument(QPainter& painter)
{
    painter.setRenderHint(QPainter::Antialiasing);

    RenderContext ctx;
    ctx.chordTolerance = m_camera.pixelsToWorld(0.25);
    ctx.pixelSize = m_camera.pixelsToWorld(1.0);
    ctx.viewBox = BBox2d(m_camera.screenToWorld({0, double(height())}),
                         m_camera.screenToWorld({double(width()), 0}));
    ctx.doc = m_doc;

    // Gerber clear polarity (LPC, "gpol":"C") is an ERASE within its own
    // Gerber layer only: a clearance in a copper plane is a hole in that
    // plane, never a window through the layers painted below it. Painting
    // LPC with the background color would fake exactly that bug, and
    // QPainter composition modes on the shared pixmap would erase every
    // layer at once. So each layer that CONTAINS clear entities is composed
    // in its own transparent ARGB image (dark = paint, clear = punch a
    // transparent hole with CompositionMode_Clear) and composited onto the
    // canvas in one blit when its first entity comes up in draw order —
    // paint order inside the layer AND the layer's place in the global
    // stack are both preserved. Translucent layers (alpha < 100) take the
    // same offscreen path: the whole-layer image is blitted with the
    // layer's opacity, so a faded layer fades as ONE surface (overlapping
    // traces do not darken). Opaque LPC-free layers keep the direct path.
    std::set<int64_t> composeSet;
    for (const EntityId id : m_doc->drawOrder()) {
        const Entity* e = m_doc->entity(id);
        if (e && e->extra().value(QLatin1String("gpol")).toString() ==
                     QLatin1String("C"))
            composeSet.insert(e->layerId());
    }
    for (const Layer& l : m_doc->layers())
        if (l.alpha < 100)
            composeSet.insert(l.id);
    std::set<int64_t> composedLayers;

    // Paint order (G2 layer stack): entities are stable-sorted by their
    // layer's rank — lower ranks paint first, ties keep pure document draw
    // order. When every rank is 0 (any pre-G2 document) the sort is a
    // no-op and rendering is bit-identical to the historic behavior.
    std::vector<EntityId> paintOrder = m_doc->drawOrder();
    {
        std::unordered_map<int64_t, int> rankOf;
        bool anyRank = false;
        for (const Layer& l : m_doc->layers()) {
            rankOf[l.id] = l.rank;
            anyRank = anyRank || l.rank != 0;
        }
        if (anyRank) {
            const auto rankOfEntity = [&](EntityId id) {
                const Entity* e = m_doc->entity(id);
                if (!e)
                    return 0;
                const auto it = rankOf.find(e->layerId());
                return it == rankOf.end() ? 0 : it->second;
            };
            std::stable_sort(paintOrder.begin(), paintOrder.end(),
                             [&](EntityId a, EntityId b) {
                                 return rankOfEntity(a) < rankOfEntity(b);
                             });
        }
    }

    for (const EntityId id : paintOrder) {
        const Entity* e = m_doc->entity(id);
        if (!e)
            continue;
        const Layer* layer = m_doc->layer(e->layerId());
        if (layer && !layer->visible)
            continue;
        // PCBVIS: a hidden object family is not painted here, and the same
        // predicate keeps it out of picking (finishRubberBand/entityHidden).
        if (kindHidden(*e))
            continue;
        // While sketching on a face OR on a bare world plane, ISOLATE the
        // sketch context (Fusion behaviour): the canvas shows the sketch
        // plane's coordinates (u,v), so model-space 2D entities live in a
        // DIFFERENT plane — overlaying them looked like "the sketch is
        // misaligned/rotated". Show only the (optional) blue face outline and
        // the entities of the ACTIVE sketch.
        if (!m_sketchRef.empty() || m_sketchIsolate) {
            if (QLatin1String(e->typeName()) == QLatin1String("solid"))
                continue;
            const int64_t active = m_doc->activeSketch();
            if (active != 0 && m_doc->entitySketch(id) != active)
                continue;
        }
        if (composeSet.count(e->layerId())) {
            // Composed as a whole (with its own culling) on first contact;
            // later entities of the layer are already in the blit.
            if (composedLayers.insert(e->layerId()).second)
                composeLayer(painter, e->layerId(), ctx);
            continue;
        }
        // View culling.
        if (!m_doc->entityBounds(*e).intersects(ctx.viewBox))
            continue;
        ++m_lastPainted;
        ctx.resolvedColor = m_doc->resolveColor(*e);
        PrimitiveList list;
        e->buildPrimitives(ctx, list);
        // The MASK attenuates: the object stays where it is, at kMaskAlpha, so
        // what the query left out is still legible (Altium dims, it never hides).
        if (m_mask && m_mask->masked(id)) {
            const qreal saved = painter.opacity();
            painter.setOpacity(saved * query::kMaskAlpha);
            drawPrimitives(painter, list);
            painter.setOpacity(saved);
        } else {
            drawPrimitives(painter, list);
        }
    }
}

void CanvasWidget::composeLayer(QPainter& target, int64_t layerId,
                                RenderContext& ctx)
{
    QImage image(size() * devicePixelRatioF(),
                 QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(devicePixelRatioF());
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);

    for (const EntityId id : m_doc->drawOrder()) {
        const Entity* e = m_doc->entity(id);
        if (!e || e->layerId() != layerId)
            continue;
        if (kindHidden(*e))
            continue;
        if (!m_doc->entityBounds(*e).intersects(ctx.viewBox))
            continue;
        ++m_lastPainted;
        const bool clear = e->extra().value(QLatin1String("gpol")).toString() ==
                           QLatin1String("C");
        // Clear entities erase whatever the layer painted so far (their
        // shape's alpha is what matters, the color is irrelevant).
        p.setCompositionMode(clear ? QPainter::CompositionMode_Clear
                                   : QPainter::CompositionMode_SourceOver);
        ctx.resolvedColor = m_doc->resolveColor(*e);
        PrimitiveList list;
        e->buildPrimitives(ctx, list);
        if (m_mask && m_mask->masked(id)) {
            const qreal saved = p.opacity();
            p.setOpacity(saved * query::kMaskAlpha);
            drawPrimitives(p, list);
            p.setOpacity(saved);
        } else {
            drawPrimitives(p, list);
        }
    }
    p.end();
    // Layer opacity applies to the composite as a whole (default 100 =
    // opaque, the historic blit).
    const Layer* layer = m_doc->layer(layerId);
    const int alpha = layer ? layer->alpha : 100;
    if (alpha >= 100) {
        target.drawImage(QPointF(0, 0), image);
    } else {
        const qreal saved = target.opacity();
        target.setOpacity(saved * (alpha / 100.0));
        target.drawImage(QPointF(0, 0), image);
        target.setOpacity(saved);
    }
}

void CanvasWidget::drawPrimitives(QPainter& painter, const PrimitiveList& list,
                                  const QColor& overrideColor) const
{
    for (const StrokePrimitive& s : list.strokes) {
        if (s.points.size() < 2)
            continue;
        const QColor color =
            overrideColor.isValid() ? overrideColor : QColor::fromRgb(s.rgb);
        QPen pen(color);
        if (s.width > 0.0) {
            // World-width stroke (Gerber round-aperture trace): round caps
            // and joins reproduce the aperture footprint exactly.
            pen.setWidthF(s.width * m_camera.scale());
            pen.setCapStyle(Qt::RoundCap);
            pen.setJoinStyle(Qt::RoundJoin);
        } else {
            pen.setWidthF(overrideColor.isValid() ? 2.0 : 0.0); // 0 = cosmetic 1px
        }
        pen.setCosmetic(true);
        painter.setPen(pen);

        QPainterPath path(m_camera.worldToScreen(s.points.front()));
        for (size_t i = 1; i < s.points.size(); ++i)
            path.lineTo(m_camera.worldToScreen(s.points[i]));
        if (s.closed)
            path.closeSubpath();
        if (s.filled)
            painter.fillPath(path, color);
        else
            painter.drawPath(path);
    }

    for (const TextPrimitive& t : list.texts) {
        const QColor color = overrideColor.isValid() ? overrideColor : QColor::fromRgb(t.rgb);
        const double px = t.height * m_camera.scale();
        if (px < 2.0) { // LOD: too small to read, draw a bar
            painter.setPen(QPen(color, 0));
            const QPointF a = m_camera.worldToScreen(t.pos);
            painter.drawLine(a, a + QPointF(t.text.size() * px * 0.6, 0));
            continue;
        }
        QFont font(QStringLiteral("DejaVu Sans"));
        font.setPixelSize(std::max(1, int(std::lround(px))));
        painter.save();
        painter.setPen(color);
        painter.setFont(font);
        const QPointF anchor = m_camera.worldToScreen(t.pos);
        painter.translate(anchor);
        painter.rotate(-t.rotation * 180.0 / M_PI);
        double dx = 0;
        const double w = QFontMetricsF(font).horizontalAdvance(t.text);
        if (t.hAlign == TextHAlign::Center)
            dx = -w / 2;
        else if (t.hAlign == TextHAlign::Right)
            dx = -w;
        painter.drawText(QPointF(dx, 0), t.text);
        painter.restore();
    }
}

void CanvasWidget::drawSnapGlyph(QPainter& p) const
{
    if (!m_activeSnap)
        return;
    const QPointF c = m_camera.worldToScreen(m_activeSnap->point);
    const double r = 6.0;
    p.setPen(QPen(kSnapGlyph, 2));
    p.setBrush(Qt::NoBrush);
    switch (m_activeSnap->kind) {
    case SnapKind::Endpoint: // square
        p.drawRect(QRectF(c.x() - r, c.y() - r, 2 * r, 2 * r));
        break;
    case SnapKind::Midpoint: // triangle
        p.drawPolygon(QPolygonF({{c.x(), c.y() - r},
                                 {c.x() - r, c.y() + r},
                                 {c.x() + r, c.y() + r}}));
        break;
    case SnapKind::Center: // circle
        p.drawEllipse(c, r, r);
        break;
    case SnapKind::Quadrant: // diamond
        p.drawPolygon(QPolygonF(
            {{c.x(), c.y() - r}, {c.x() + r, c.y()}, {c.x(), c.y() + r}, {c.x() - r, c.y()}}));
        break;
    case SnapKind::Intersection: // X
        p.drawLine(QPointF(c.x() - r, c.y() - r), QPointF(c.x() + r, c.y() + r));
        p.drawLine(QPointF(c.x() - r, c.y() + r), QPointF(c.x() + r, c.y() - r));
        break;
    case SnapKind::Perpendicular: // right-angle mark
        p.drawLine(QPointF(c.x() - r, c.y() - r), QPointF(c.x() - r, c.y() + r));
        p.drawLine(QPointF(c.x() - r, c.y() + r), QPointF(c.x() + r, c.y() + r));
        break;
    default:
        p.drawEllipse(c, 2, 2);
        break;
    }
}

void CanvasWidget::paintEvent(QPaintEvent*)
{
    m_camera.setViewport(size());
    if (m_staticDirty || m_staticLayer.size() != size() * devicePixelRatioF())
        rebuildStaticLayer();

    QPainter p(this);
    p.drawPixmap(0, 0, m_staticLayer);
    p.setRenderHint(QPainter::Antialiasing);

    // Selection highlight.
    if (m_doc && m_selection && !m_selection->isEmpty()) {
        RenderContext ctx;
        ctx.chordTolerance = m_camera.pixelsToWorld(0.25);
        ctx.pixelSize = m_camera.pixelsToWorld(1.0);
        ctx.viewBox = BBox2d(m_camera.screenToWorld({0, double(height())}),
                             m_camera.screenToWorld({double(width()), 0}));
        ctx.doc = m_doc;
        for (const EntityId id : m_selection->ids()) {
            const Entity* e = m_doc->entity(id);
            if (!e)
                continue;
            PrimitiveList list;
            e->buildPrimitives(ctx, list);
            drawPrimitives(p, list, kSelection);
        }
    }

    if (m_processor && !m_processor->hasActiveCommand())
        drawGrips(p);

    // E2 — the hover highlight. A CAM tool answers the question "what would I
    // grab here" before the click; the colour is distinct from the selection so
    // hovering never looks like selecting.
    if (m_doc && m_hover != kInvalidEntityId && m_hover != EntityId(-1) &&
        !(m_selection && m_selection->contains(m_hover))) {
        if (const Entity* e = m_doc->entity(m_hover)) {
            RenderContext ctx;
            ctx.chordTolerance = m_camera.pixelsToWorld(0.25);
            ctx.pixelSize = m_camera.pixelsToWorld(1.0);
            ctx.viewBox = BBox2d(m_camera.screenToWorld({0, double(height())}),
                                 m_camera.screenToWorld({double(width()), 0}));
            ctx.doc = m_doc;
            PrimitiveList list;
            e->buildPrimitives(ctx, list);
            drawPrimitives(p, list, kHover);
        }
    }

    // PCB-A1 — the ratsnest, over the copper and under the gesture: what the
    // board still misses, painted where the click cannot reach it.
    drawRatsnest(p);

    // Active-command preview, anchored at the effective (snapped) cursor.
    if (m_processor && m_processor->hasActiveCommand()) {
        PrimitiveList preview;
        m_processor->activeCommand()->previewAt(m_processor->ctx(), m_effectiveCursor,
                                                preview);
        if (!preview.strokes.empty()) {
            // A preview stroke carries its own colour when the command set one
            // (`rgb` != white) and its own world width when it is a real piece of
            // copper rather than a rubber band: PCBROUTE draws the pending track
            // at the width the rules resolved, in the copper colour — or in RED
            // when the clearance probe already knows the segment it is about to
            // lay would be refused, which is the "signalé avant validation" half
            // of the routing gesture.
            for (const StrokePrimitive& s : preview.strokes) {
                if (s.points.size() < 2)
                    continue;
                const bool ownColour = s.rgb != 0xFFFFFF;
                QPen pen(ownColour ? QColor::fromRgb(s.rgb) : QPen(kPreview).color());
                if (s.width > 0.0) {
                    // World width -> pixels, so the rubber band looks like the
                    // copper it will become.
                    pen.setWidthF(std::max(2.0, s.width / m_camera.pixelsToWorld(1.0)));
                    pen.setStyle(Qt::SolidLine);
                    pen.setCosmetic(false);
                } else {
                    pen.setCosmetic(true);
                    pen.setStyle(Qt::DashLine);
                }
                p.setPen(pen);
                QPainterPath path(m_camera.worldToScreen(s.points.front()));
                for (size_t i = 1; i < s.points.size(); ++i)
                    path.lineTo(m_camera.worldToScreen(s.points[i]));
                if (s.closed)
                    path.closeSubpath();
                p.drawPath(path);
            }
        }
    }

    // Transient result overlay (MINDIST witness line/ticks): stays visible
    // until the next command starts (the processor clears it). Never part
    // of contentImage(), so clean captures stay geometry-only.
    if (m_processor) {
        const PrimitiveList& ov = m_processor->ctx().overlay();
        if (!ov.strokes.empty()) {
            // Two passes: a dark solid halo underneath, then the bright
            // dashes — a 1px dashed pink line is invisible at board scale
            // on red copper; the halo keeps it readable without zooming.
            QPen halo(QColor(20, 8, 16), 4.0);
            halo.setCosmetic(true);
            QPen pen(kMeasure, 1.8);
            pen.setCosmetic(true);
            pen.setStyle(Qt::DashLine);
            std::vector<QPainterPath> paths;
            for (const StrokePrimitive& s : ov.strokes) {
                if (s.points.size() < 2)
                    continue;
                QPainterPath path(m_camera.worldToScreen(s.points.front()));
                for (size_t i = 1; i < s.points.size(); ++i)
                    path.lineTo(m_camera.worldToScreen(s.points[i]));
                if (s.closed)
                    path.closeSubpath();
                paths.push_back(std::move(path));
            }
            p.setPen(halo);
            for (const QPainterPath& path : paths)
                p.drawPath(path);
            p.setPen(pen);
            for (const QPainterPath& path : paths)
                p.drawPath(path);
        }
    }

    // Grip drag ghost.
    if (m_grip.active && m_doc) {
        if (const Entity* e = m_doc->entity(m_grip.id)) {
            auto ghost = e->clone();
            ghost->moveGrip(m_grip.index, m_effectiveCursor);
            RenderContext gc;
            gc.chordTolerance = m_camera.pixelsToWorld(0.5);
            gc.pixelSize = m_camera.pixelsToWorld(1.0);
            gc.doc = m_doc;
            PrimitiveList gl;
            ghost->buildPrimitives(gc, gl);
            drawPrimitives(p, gl, kPreview);
        }
    }

    // PCB-A3 — the object-drag ghost: the plan the release will write, painted
    // where it would land (red when the shared rule refuses the move).
    drawDragPreview(p);

    // Rubber-band selection rectangle.
    if (m_rubberBand) {
        const bool window = m_cursorPx.x() >= m_rubberStart.x();
        QColor c = window ? kRubberWindow : kRubberCrossing;
        p.setPen(QPen(c, 0, window ? Qt::SolidLine : Qt::DashLine));
        c.setAlpha(40);
        p.setBrush(c);
        p.drawRect(QRectF(m_rubberStart, m_cursorPx).normalized());
        p.setBrush(Qt::NoBrush);
    }

    // Sketch-on-face reference: the picked face's outline, projected into the
    // sketch plane, so you draw ON the real face (holes and all).
    if (!m_sketchRef.empty()) {
        QPen refPen(QColor(90, 200, 255, 180), 0, Qt::DashLine);
        p.setPen(refPen);
        for (const std::vector<Vec2d>& loop : m_sketchRef) {
            if (loop.size() < 2)
                continue;
            QPainterPath path(m_camera.worldToScreen(loop.front()));
            for (size_t i = 1; i < loop.size(); ++i)
                path.lineTo(m_camera.worldToScreen(loop[i]));
            p.drawPath(path);
        }
    }

    drawSnapGlyph(p);

    // UCS icon: the sketch/world coordinate system — red X, green Y, at the
    // origin when visible, pinned to the lower-left corner otherwise (AutoCAD
    // behaviour). In a face sketch this IS the sketch frame, so you always
    // know which way the axes run.
    {
        const QPointF o = m_camera.worldToScreen({0, 0});
        const bool onScreen = o.x() >= 0 && o.x() <= width() && o.y() >= 0 &&
                              o.y() <= height();
        const QPointF base =
            onScreen ? o : QPointF(34.0, double(height()) - 34.0);
        const double len = 34.0;
        QPen xPen(QColor(235, 80, 80), 2);
        QPen yPen(QColor(90, 210, 110), 2);
        p.setPen(xPen);
        p.drawLine(base, base + QPointF(len, 0));
        p.drawLine(base + QPointF(len, 0), base + QPointF(len - 6, -4));
        p.drawLine(base + QPointF(len, 0), base + QPointF(len - 6, 4));
        p.drawText(base + QPointF(len + 4, 4), QStringLiteral("X"));
        p.setPen(yPen);
        p.drawLine(base, base + QPointF(0, -len));
        p.drawLine(base + QPointF(0, -len), base + QPointF(-4, -len + 6));
        p.drawLine(base + QPointF(0, -len), base + QPointF(4, -len + 6));
        p.drawText(base + QPointF(-4, -len - 6), QStringLiteral("Y"));
        // A small square marks the exact origin.
        p.setPen(QPen(QColor(200, 200, 210), 1));
        p.drawRect(QRectF(base.x() - 3, base.y() - 3, 6, 6));
    }

    // Crosshair at the effective position (shows the snap/ortho pull).
    const QPointF cross = commandWantsPoint()
                              ? m_camera.worldToScreen(m_effectiveCursor)
                              : m_cursorPx;
    p.setPen(QPen(kCrosshair, 0));
    p.drawLine(QPointF(0, cross.y()), QPointF(width(), cross.y()));
    p.drawLine(QPointF(cross.x(), 0), QPointF(cross.x(), height()));

    // E5: what this view IS and what it is showing, last so nothing covers it.
    drawCaption(p);
}

void CanvasWidget::resizeEvent(QResizeEvent*)
{
    m_staticDirty = true;
}

bool CanvasWidget::commandWantsPoint() const
{
    if (!m_processor || !m_processor->hasActiveCommand())
        return false;
    const InputKind k = m_processor->currentRequest().kind;
    return k == InputKind::Point || k == InputKind::Distance || k == InputKind::Number;
}

Vec2d CanvasWidget::effectivePoint(const Vec2d& cursorWorld)
{
    m_activeSnap.reset();
    if (!m_doc)
        return cursorWorld;

    // 1. Object snap (also active while dragging a grip).
    if (m_snapSettings.enabled && (commandWantsPoint() || m_grip.active)) {
        const std::optional<Vec2d> perpBase =
            m_processor->ctx().lastPoint().lengthSq() > 0
                ? std::optional<Vec2d>(m_processor->ctx().lastPoint())
                : std::nullopt;
        m_activeSnap = snapQuery(*m_doc, cursorWorld, m_camera.pixelsToWorld(10.0),
                                 m_snapSettings, perpBase);
        if (m_activeSnap)
            return m_activeSnap->point;
    }

    Vec2d p = cursorWorld;

    // 2. Ortho / polar relative to the rubber-band base.
    if (commandWantsPoint()) {
        const Vec2d base = m_processor->ctx().lastPoint();
        const Vec2d d = p - base;
        if (m_ortho && d.length() > kGeomTol) {
            p = std::fabs(d.x) >= std::fabs(d.y) ? Vec2d{p.x, base.y} : Vec2d{base.x, p.y};
        } else if (m_polar && d.length() > kGeomTol) {
            const double step = 15.0 * M_PI / 180.0;
            const double snapped = std::round(d.angle() / step) * step;
            p = base + Vec2d::polar(d.length(), snapped);
        }
    }

    // 3. Grid snap.
    if (m_gridSnap && !m_activeSnap) {
        p.x = std::round(p.x / m_gridSpacing) * m_gridSpacing;
        p.y = std::round(p.y / m_gridSpacing) * m_gridSpacing;
    }
    return p;
}

std::optional<std::pair<EntityId, int>> CanvasWidget::gripAt(const QPointF& px) const
{
    if (!m_doc || !m_selection)
        return std::nullopt;
    for (const EntityId id : m_selection->ids()) {
        const Entity* e = m_doc->entity(id);
        if (!e)
            continue;
        const auto grips = e->gripPoints();
        for (size_t i = 0; i < grips.size(); ++i) {
            const QPointF g = m_camera.worldToScreen(grips[i]);
            if (QLineF(g, px).length() <= 6.0)
                return std::make_pair(id, int(i));
        }
    }
    return std::nullopt;
}

void CanvasWidget::drawGrips(QPainter& p) const
{
    if (!m_doc || !m_selection || m_selection->isEmpty())
        return;
    p.setPen(QPen(Qt::white, 0));
    for (const EntityId id : m_selection->ids()) {
        const Entity* e = m_doc->entity(id);
        if (!e)
            continue;
        for (const Vec2d& g : e->gripPoints()) {
            const QPointF s = m_camera.worldToScreen(g);
            p.fillRect(QRectF(s.x() - 4, s.y() - 4, 8, 8),
                       (m_grip.active && m_grip.id == id) ? kPreview : kGrip);
        }
    }
}

void CanvasWidget::mousePressEvent(QMouseEvent* event)
{
    setFocus(); // so Enter/Space repeat-last works right after a click
    if (event->button() == Qt::LeftButton && m_spacePan) {
        // Space held (AutoCAD-style pan): the left button drags the view.
        m_panning = true;
        m_spacePanned = true;
        m_panLast = event->position();
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() == Qt::MiddleButton) {
        m_panning = true;
        m_panLast = event->position();
        setCursor(Qt::ClosedHandCursor);
        return;
    }
    if (event->button() == Qt::RightButton) {
        // AutoCAD/nanoCAD: right-click = Enter. Mid-command it accepts the
        // default / finishes the step; idle it repeats the last command.
        // At a KEYWORD prompt it lists the options at the cursor instead —
        // click one rather than typing it.
        if (m_processor && m_processor->hasActiveCommand()) {
            if (m_processor->currentRequest().kind == InputKind::Keyword) {
                const QString prompt = m_processor->currentRequest().prompt;
                const int lb = prompt.indexOf(QLatin1Char('['));
                const int rb = prompt.indexOf(QLatin1Char(']'));
                if (lb >= 0 && rb > lb) {
                    const QStringList options =
                        prompt.mid(lb + 1, rb - lb - 1).split(QLatin1Char('/'));
                    QMenu menu(this);
                    for (const QString& opt : options)
                        menu.addAction(opt.trimmed());
                    menu.addSeparator();
                    QAction* accept = menu.addAction(QStringLiteral("(default)"));
                    QAction* chosen =
                        menu.exec(event->globalPosition().toPoint());
                    if (chosen == accept)
                        m_processor->provideInput(InputValue::makeFinish());
                    else if (chosen)
                        m_processor->provideInput(InputValue::makeKeyword(
                            chosen->text().toUpper()));
                    if (chosen) {
                        emit interaction();
                        markDocumentDirty();
                    }
                    return;
                }
            }
            m_processor->provideInput(InputValue::makeFinish());
            emit interaction();
            markDocumentDirty();
        } else {
            if (!m_readOnly)
                emit repeatLastRequested(); // a companion view has no command bar
        }
        return;
    }
    if (event->button() == Qt::LeftButton) {
        // During a point-consuming command, clicks are input, not selection.
        if (m_processor && m_processor->hasActiveCommand()) {
            handleLeftClick(m_effectiveCursor, event->modifiers());
            return;
        }
        // Grip drag takes precedence over selection (never on a read-only
        // companion view: it shows the other side of a link, it does not edit it).
        if (!m_readOnly) {
            if (const auto grip = gripAt(event->position())) {
                m_grip.active = true;
                m_grip.id = grip->first;
                m_grip.index = grip->second;
                return;
            }
            // PCB-A3 — the press ARMS the object drag (component / segment /
            // track end). It stays a selection click unless the pointer travels,
            // so nothing about clicking an object changed for a hand that clicks.
            // PCB-20 — Shift asks for the track END under the pointer instead of
            // what the click would have taken (see beginObjectDrag).
            if (beginObjectDrag(m_camera.screenToWorld(event->position()),
                                event->position(),
                                event->modifiers().testFlag(Qt::ShiftModifier))) {
                setCursor(Qt::ClosedHandCursor);
                return;
            }
        }
        // Otherwise: pick or start a rubber band, decided on release/move.
        m_rubberBand = true;
        m_rubberStart = event->position();
    }
}

void CanvasWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (m_processor)
        m_processor->ctx().setPickTolerance(pickTolerance());
    m_cursorPx = event->position();
    if (m_panning) {
        m_camera.panPixels(event->position() - m_panLast);
        m_panLast = event->position();
        m_staticDirty = true;
    }
    m_effectiveCursor = effectivePoint(m_camera.screenToWorld(m_cursorPx));
    if (m_processor)
        m_processor->ctx().setPointerHint(m_effectiveCursor);
    // PCB-A3 — a drag owns the pointer while it runs: it follows the movement
    // (and repaints its preview) instead of hovering over objects.
    if (m_drag.active) {
        updateObjectDrag();
        update();
        return;
    }
    // E2 — the hover readout follows the raw cursor, not the snapped point: the
    // status bar answers "what is under my mouse", the command preview answers
    // "where would a point land".
    updateHover(m_camera.screenToWorld(m_cursorPx));
    emit cursorMoved(m_effectiveCursor.x, m_effectiveCursor.y);
    update();
}

// E2 — the CAM-style pick: the candidate the RENDERER would have painted last
// wins (hittest::pickStack), skipping what the view has taken out of reach —
// a hidden object family, a locked layer, a masked object. The full stack is
// kept for `query pick` so the answer can be justified, not just stated.
EntityId CanvasWidget::topPickable(const Vec2d& world) const
{
    if (!m_doc)
        return kInvalidEntityId;
    const std::vector<hittest::PickHit> stack = hittest::pickStack(*m_doc, world, pickTolerance());
    for (const hittest::PickHit& h : stack) {
        const Entity* e = m_doc->entity(h.id);
        if (!e || kindHidden(*e))
            continue;
        const Layer* layer = m_doc->layer(e->layerId());
        // A layer switched OFF is not painted, so it is not clickable either —
        // the same contract PCBVIS already had for the object families.
        if (layer && (!layer->visible || layer->locked))
            continue;
        if (m_mask && m_mask->masked(h.id))
            continue;
        return h.id;
    }
    return kInvalidEntityId;
}

void CanvasWidget::updateHover(const Vec2d& world)
{
    const EntityId id = topPickable(world);
    if (id == m_hover)
        return;
    m_hover = id;
    emit hoverChanged(id);
}

QJsonObject CanvasWidget::pickJson(double x, double y) const
{
    QJsonObject out;
    if (!m_doc) {
        out[QStringLiteral("count")] = 0;
        return out;
    }
    const Vec2d world{x, y};
    const double tol = pickTolerance();
    const std::vector<hittest::PickHit> stack = hittest::pickStack(*m_doc, world, tol);
    QJsonArray candidates;
    EntityId chosen = kInvalidEntityId;
    for (const hittest::PickHit& h : stack) {
        const Entity* e = m_doc->entity(h.id);
        const Layer* layer = e ? m_doc->layer(e->layerId()) : nullptr;
        const bool hidden = e && kindHidden(*e);
        const bool locked = layer && layer->locked;
        const bool masked = m_mask && m_mask->masked(h.id);
        const bool reachable = !hidden && !locked && !masked;
        QJsonObject c{
            {QStringLiteral("id"), qint64(h.id)},
            {QStringLiteral("layer_rank"), h.layerRank},
            {QStringLiteral("distance_mm"), h.distance},
            {QStringLiteral("layer"), layer ? layer->name : QString()},
            {QStringLiteral("hidden"), hidden},
            {QStringLiteral("locked"), locked},
            {QStringLiteral("masked"), masked},
            {QStringLiteral("reachable"), reachable},
        };
        if (e) {
            c[QStringLiteral("role")] =
                e->extra().value(QStringLiteral("pcb.role")).toString();
            c[QStringLiteral("net")] = e->extra().value(QStringLiteral("pcb.net")).toString();
            c[QStringLiteral("component")] =
                e->extra().value(QStringLiteral("pcb.comp")).toString();
            c[QStringLiteral("pad")] = e->extra().value(QStringLiteral("pcb.pad")).toString();
            c[QStringLiteral("type")] = QLatin1String(e->typeName());
        }
        if (chosen == kInvalidEntityId && reachable)
            chosen = h.id;
        c[QStringLiteral("chosen")] = (chosen == h.id);
        candidates.append(c);
    }
    out[QStringLiteral("point")] = QJsonArray{x, y};
    out[QStringLiteral("tolerance_mm")] = tol;
    out[QStringLiteral("count")] = candidates.size();
    out[QStringLiteral("candidates")] = candidates;
    out[QStringLiteral("chosen")] = qint64(chosen);
    out[QStringLiteral("selection")] = [&] {
        QJsonArray ids;
        if (m_selection)
            for (const EntityId id : m_selection->ids())
                ids.append(qint64(id));
        return ids;
    }();
    return out;
}

void CanvasWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::MiddleButton && m_panning) {
        m_panning = false;
        setCursor(Qt::BlankCursor);
        return;
    }
    if (event->button() == Qt::LeftButton && m_panning) {
        // End of a space-pan drag: the camera already moved in mouseMove.
        m_panning = false;
        setCursor(m_spacePan ? Qt::OpenHandCursor : Qt::BlankCursor);
        return;
    }
    if (event->button() == Qt::LeftButton && m_drag.active) {
        // PCB-A3 — the release ends the object drag. A press that never travelled
        // is a CLICK and stays one: nothing is written, the object is selected.
        if (!m_drag.moved) {
            m_drag = ObjectDrag{};
            clickSelect(m_camera.screenToWorld(event->position()),
                        event->modifiers().testFlag(Qt::ShiftModifier));
            markDocumentDirty();
            emit clicked();
            emit interaction();
            update();
            return;
        }
        finishObjectDrag(true);
        setCursor(Qt::BlankCursor);
        return;
    }
    if (event->button() == Qt::LeftButton && m_grip.active) {
        m_grip.active = false;
        if (m_doc && m_doc->entity(m_grip.id)) {
            TransactionScope scope(*m_doc, QStringLiteral("GRIP EDIT"));
            if (Entity* e = m_doc->beginModify(m_grip.id)) {
                e->moveGrip(m_grip.index, m_effectiveCursor);
                m_doc->endModify(m_grip.id);
            }
            scope.commit();
        }
        emit interaction();
        return;
    }
    if (event->button() == Qt::LeftButton && m_rubberBand) {
        m_rubberBand = false;
        finishRubberBand(event->position(), event->modifiers());
        update();
    }
}

void CanvasWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
    // Double-click while a POINT-driven command runs = "that was the last one":
    // the routing gesture ends on a double-click exactly as it ends on Enter
    // (Qt sends the second press as a double-click, so the corner under the
    // cursor was already placed by the first press — no duplicate point).
    if (event->button() == Qt::LeftButton && m_processor && m_processor->hasActiveCommand()
        && commandWantsPoint()) {
        m_processor->provideInput(InputValue::makeFinish());
        emit interaction();
        update();
        return;
    }
    // Double-click an entity with no command running -> request an editor.
    if (event->button() != Qt::LeftButton || !m_doc ||
        (m_processor && m_processor->hasActiveCommand())) {
        QWidget::mouseDoubleClickEvent(event);
        return;
    }
    const Vec2d world = m_camera.screenToWorld(event->position());
    const EntityId id = topPickable(world);
    if (id != kInvalidEntityId)
        emit editEntityRequested(id);
}

void CanvasWidget::handleLeftClick(const Vec2d& world, Qt::KeyboardModifiers)
{
    switch (m_processor->currentRequest().kind) {
    case InputKind::Point:
    case InputKind::Distance:
    case InputKind::Number:
        m_processor->provideInput(InputValue::makePoint(world));
        break;
    case InputKind::EntitySet: {
        const EntityId id = topPickable(m_camera.screenToWorld(m_cursorPx));
        if (id != kInvalidEntityId)
            m_processor->provideInput(InputValue::makeEntityRef(id));
        break;
    }
    case InputKind::Keyword:
        // Clicking at an options prompt accepts the default (like Enter),
        // so keyword stages (HATCH pattern/scale) are mouse-passable.
        m_processor->provideInput(InputValue::makeFinish());
        break;
    case InputKind::Text:
        // Same rule for a free-text OPTIONS prompt: the click says "no option,
        // take the default". Without this, a gesture command whose first stage
        // lists its options (PCBROUTE) could only be started by typing, and the
        // first click after it would go nowhere — the opposite of "click the pad
        // and route".
        m_processor->provideInput(InputValue::makeText(QString()));
        break;
    default:
        break;
    }
    emit interaction();
    // Repaint the static layer too: repeating commands (LINE, PLINE, POINT)
    // add entities inside a still-open transaction, which does not fire the
    // document-changed notification until the final Enter.
    markDocumentDirty();
}

void CanvasWidget::finishRubberBand(const QPointF& releasePos, Qt::KeyboardModifiers mods)
{
    if (!m_doc || !m_selection)
        return;
    const bool click = (releasePos - m_rubberStart).manhattanLength() < 4.0;
    const bool keep = mods.testFlag(Qt::ShiftModifier);

    if (click) {
        clickSelect(m_camera.screenToWorld(releasePos), keep);
    } else {
        const Vec2d a = m_camera.screenToWorld(m_rubberStart);
        const Vec2d b = m_camera.screenToWorld(releasePos);
        const BBox2d box(a, b);
        // Left-to-right = window (fully inside), right-to-left = crossing.
        const auto ids = releasePos.x() >= m_rubberStart.x()
                             ? hittest::window(*m_doc, box)
                             : hittest::crossing(*m_doc, box);
        if (!keep)
            m_selection->clear();
        for (const EntityId id : ids) {
            if (m_mask && m_mask->masked(id))
                continue; // masked: dim and out of reach
            if (entityHidden(id))
                continue; // PCBVIS: hidden family, out of reach too
            const Entity* e = m_doc->entity(id);
            const Layer* layer = e ? m_doc->layer(e->layerId()) : nullptr;
            if ((!layer || (!layer->locked && layer->visible)))
                m_selection->add(id);
        }
    }
    emit clicked(); // E5: a gesture, not a programmatic change
    emit interaction();
}

void CanvasWidget::wheelEvent(QWheelEvent* event)
{
    const double steps = event->angleDelta().y() / 120.0;
    m_camera.zoomAt(event->position(), std::pow(1.2, steps));
    m_staticDirty = true;
    update();
}

void CanvasWidget::keyPressEvent(QKeyEvent* event)
{
    // E6: while the routing gesture runs, the keymap owns the keys it names for that
    // stage (Backspace, Shift+W, Shift+Space, Tab, numpad + - *, Ctrl+L, Shift+E,
    // Shift+F1, Shift+R, Ctrl+Shift+G). Tried BEFORE the printable-character hand-off,
    // so 'Tab' or '3' reach the route instead of the command bar — and ONLY while a
    // route is running, which is what keeps them from stealing ordinary typing.
    if (handleKeymapKey(event))
        return;
    if (event->key() == Qt::Key_Escape) {
        // PCB-A3 — Escape during a drag drops the gesture: the preview leaves and
        // nothing is ever written (a cancel is never a half-move).
        if (m_drag.active) {
            finishObjectDrag(false);
            setCursor(Qt::BlankCursor);
            emit interaction();
            update();
            return;
        }
        if (m_processor && m_processor->hasActiveCommand())
            m_processor->cancelActive();
        else if (m_selection)
            m_selection->clear();
        emit interaction();
        update();
        return;
    }
    if (event->key() == Qt::Key_Space &&
        !(m_processor && m_processor->hasActiveCommand())) {
        // Space arms panning while idle (AutoCAD/Altium habit). While a
        // command runs, Space keeps its other job: accept / finish the step.
        if (!event->isAutoRepeat()) {
            m_spacePan = true;
            m_spacePanned = false;
            setCursor(Qt::OpenHandCursor);
        }
        return;
    }
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
        event->key() == Qt::Key_Space) {
        if (m_processor && m_processor->hasActiveCommand()) {
            m_processor->provideInput(InputValue::makeFinish());
            emit interaction();
            markDocumentDirty();
            return;
        }
        emit typed(QString()); // empty = repeat-last handled upstream
        return;
    }
    // Any printable character: hand off to the command bar.
    const QString text = event->text();
    if (!text.isEmpty() && text[0].isPrint()) {
        emit typed(text);
        return;
    }
    QWidget::keyPressEvent(event);
}

void CanvasWidget::keyReleaseEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Space && m_spacePan) {
        if (event->isAutoRepeat())
            return;
        const bool panned = m_spacePanned;
        m_spacePan = false;
        m_spacePanned = false;
        if (m_panning)
            m_panning = false;
        setCursor(Qt::BlankCursor);
        if (!panned)
            emit typed(QString()); // a tap (no drag) still means "repeat last"
        return;
    }
    QWidget::keyReleaseEvent(event);
}

// ---------------------------------------------------------------- E6: the keymap

QString CanvasWidget::eventChord(const QKeyEvent* event) const
{
    QString out;
    const Qt::KeyboardModifiers m = event->modifiers();
    if (m.testFlag(Qt::ControlModifier))
        out += QStringLiteral("Ctrl+");
    if (m.testFlag(Qt::AltModifier))
        out += QStringLiteral("Alt+");
    if (m.testFlag(Qt::ShiftModifier))
        out += QStringLiteral("Shift+");
    if (m.testFlag(Qt::MetaModifier))
        out += QStringLiteral("Meta+");
    // Qt cannot express a numeric-keypad key inside a QKeySequence, so the canonical
    // form keeps the keypad as a prefix: "Numpad+", "Numpad-", "Numpad*". This is what
    // lets Altium's "+/*/-" live in the keymap file like any other chord.
    if (m.testFlag(Qt::KeypadModifier))
        out += QStringLiteral("Numpad");
    out += QKeySequence(event->key()).toString(QKeySequence::PortableText);
    return out;
}

// QWidget::event() gives Tab to the focus chain before keyPressEvent is reached, so
// a routing key that IS Tab — Altium's properties panel, and the gloss scope after
// Ctrl+Shift+G — would never arrive. The keymap is asked first, and ONLY while a
// route runs (handleKeymapKey refuses otherwise), so Tab still moves focus normally
// everywhere else.
bool CanvasWidget::event(QEvent* event)
{
    if (event->type() == QEvent::KeyPress) {
        auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)
            if (handleKeymapKey(key))
                return true;
    }
    return QWidget::event(event);
}

bool CanvasWidget::handleKeymapKey(QKeyEvent* event)
{
    if (!m_processor || !m_processor->hasActiveCommand())
        return false;
    const Command* active = m_processor->activeCommand();
    if (!active || !active->isRoutingGesture())
        return false; // the keymap binds keys for ROUTING gestures, and the command says so
    const Keymap& map = Keymap::active();
    const KeyBinding* b = map.byChord(eventChord(event));
    if (!b) {
        // X11 does not always report the numeric keypad as a keypad: without NumLock
        // a KP_Add arrives as a plain '+' with no KeypadModifier. Altium's binding IS
        // the keypad ("+ or * (numeric keypad) … dropping a via"), so during a route
        // the bare key is accepted as its keypad twin. Outside a route nothing is
        // stolen: this fallback only runs with the gesture active.
        const QString plain = QKeySequence(event->key()).toString(QKeySequence::PortableText);
        if (plain == QLatin1String("+") || plain == QLatin1String("-")
            || plain == QLatin1String("*"))
            b = map.byChord(QStringLiteral("Numpad") + plain);
    }
    if (!b || b->scope != KeyScope::Route || b->status != KeyStatus::Implemented)
        return false;
    return routeGestureAction(b->action);
}

bool CanvasWidget::routeGestureAction(const QString& action)
{
    if (!m_processor)
        return false;
    const bool routing = m_processor->hasActiveCommand()
                         && m_processor->activeCommand()->isRoutingGesture();
    const auto feed = [this](const QString& keyword, const QString& value = QString()) {
        m_processor->provideInput(InputValue::makeKeyword(keyword));
        if (!value.isEmpty())
            m_processor->provideInput(InputValue::makeText(value));
        emit interaction();
        markDocumentDirty();
    };

    if (action == QLatin1String("pcb.route.snap")) {
        // A view toggle, not a document edit: Altium's Shift+E flips which objects
        // pull the cursor. It must NOT go through the processor — a command line
        // would be swallowed as input by the running route.
        m_snapSettings.enabled = !m_snapSettings.enabled;
        emit interaction();
        update();
        return true;
    }
    if (!routing) {
        // Reached from the Route menu while nothing is being routed: the caller says
        // so in the command history. A keyword fed here would land in the void (or in
        // whatever command happens to be running).
        return false;
    }
    if (action == QLatin1String("pcb.route.back"))
        feed(QStringLiteral("BACK"));
    else if (action == QLatin1String("pcb.route.layer.next")
             || action == QLatin1String("pcb.route.layer.next.alias"))
        feed(QStringLiteral("NEXTLAYER"));
    else if (action == QLatin1String("pcb.route.layer.prev"))
        feed(QStringLiteral("PREVLAYER"));
    else if (action == QLatin1String("pcb.route.layer.choose"))
        showRouteLayerMenu();
    else if (action == QLatin1String("pcb.route.corner"))
        feed(QStringLiteral("ANGLE"), QStringLiteral("NEXT")); // cycle in one keystroke
    else if (action == QLatin1String("pcb.route.width"))
        feed(QStringLiteral("WIDTH")); // opens the width prompt, like Altium's dialog
    else if (action == QLatin1String("pcb.route.width.mode"))
        feed(QStringLiteral("WIDTH"), QStringLiteral("NEXT")); // Altium's `3`
    else if (action == QLatin1String("pcb.route.conflict"))
        feed(QStringLiteral("CONFLICT"), QStringLiteral("NEXT")); // Altium's Shift+R cycle
    else if (action == QLatin1String("pcb.route.gloss"))
        feed(QStringLiteral("GLOSS"), QStringLiteral("NEXT")); // Altium's Ctrl+Shift+G, live
    else if (action == QLatin1String("pcb.route.props"))
        feed(QStringLiteral("PROPS"));
    else if (action == QLatin1String("pcb.route.hotkeys"))
        feed(QStringLiteral("HOTKEYS"));
    else
        return false;
    return true;
}

void CanvasWidget::showRouteLayerMenu()
{
    if (!m_processor || !m_doc)
        return;
    // The board's OWN copper: a two-layer board offers TOP and BOTTOM, a four-layer
    // board offers its two inner layers too. Nothing is invented for a layer the
    // document does not carry.
    std::vector<int> layers;
    for (int n = 1; n <= 32; ++n)
        if (m_doc->layerByName(pcb::pcbLayerInfo(n).name))
            layers.push_back(n);
    if (layers.size() < 2) {
        layers = {1, 32};
    }
    QMenu menu(this);
    menu.addAction(QStringLiteral("Routing layer (Altium Ctrl+L)"))->setEnabled(false);
    menu.addSeparator();
    for (const int n : layers) {
        QAction* a = menu.addAction(QStringLiteral("%1  (%2)")
                                        .arg(pcb::pcbLayerField(n))
                                        .arg(n));
        connect(a, &QAction::triggered, this, [this, n] {
            // The same two inputs the "VIA <layer>" keyword takes: a layer change in
            // the middle of a route IS a via at the point the route has reached.
            m_processor->provideInput(InputValue::makeKeyword(QStringLiteral("VIA")));
            m_processor->provideInput(InputValue::makeText(QString::number(n)));
            emit interaction();
            markDocumentDirty();
        });
    }
    menu.exec(QCursor::pos());
}

void CanvasWidget::contextMenuEvent(QContextMenuEvent* event)
{
    // Right CLICK means Enter on this canvas (the AutoCAD gesture S3.3 and E3 rely
    // on, and that mousePressEvent already handles). The context MENU is therefore
    // the keyboard one — the Menu key or Shift+F10 — and it shows the keymap for
    // where you actually are: the routing actions mid-gesture, the window-wide ones
    // otherwise. Every entry carries its chord, because a shortcut that appears
    // nowhere is a shortcut nobody finds.
    if (event->reason() != QContextMenuEvent::Keyboard)
        return;
    const Keymap& map = Keymap::active();
    const bool routing = m_processor && m_processor->hasActiveCommand()
                         && m_processor->activeCommand()->isRoutingGesture();

    QMenu menu(this);
    menu.addAction(routing ? QStringLiteral("Routing — while the route runs")
                           : QStringLiteral("PCB commands"))
        ->setEnabled(false);
    menu.addSeparator();
    int shown = 0;
    for (const KeyBinding& b : map.bindings()) {
        if (b.status != KeyStatus::Implemented || b.chord.isEmpty())
            continue;
        if (b.installedBy != QLatin1String("keymap"))
            continue; // the standard File/Edit keys live in those menus already
        if (routing && b.scope != KeyScope::Route)
            continue;
        QAction* a = nullptr;
        if (routing) {
            a = menu.addAction(QStringLiteral("%1\t%2").arg(b.label, b.chord));
            const QString id = b.action;
            connect(a, &QAction::triggered, this, [this, id] { routeGestureAction(id); });
        } else if (!b.command.isEmpty()) {
            // Outside a gesture the menu runs the COMMAND the same action stands for
            // (Ctrl+W starts the route, Shift+E flips snapping); identical behaviour,
            // different entry point.
            a = menu.addAction(QStringLiteral("%1\t%2").arg(b.label, b.chord));
            const QString command = b.command;
            connect(a, &QAction::triggered, this, [this, command] {
                emit commandRequested(command);
            });
        } else {
            // A gesture-only action keeps its row, greyed, with its chord: you can see
            // that Shift+W exists before you are inside a route.
            a = menu.addAction(QStringLiteral("%1  (during a route)\t%2").arg(b.label, b.chord));
            a->setEnabled(false);
        }
        ++shown;
    }
    if (shown == 0)
        menu.addAction(QStringLiteral("(the keymap binds nothing at this stage)"))->setEnabled(false);
    menu.exec(event->globalPos());
}

} // namespace viki
