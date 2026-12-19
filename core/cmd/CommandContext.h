#pragma once

#include <QByteArray>
#include <QString>

#include "doc/Document.h"
#include "doc/SelectionSet.h"
#include "pcb/CrossSelect.h"
#include "pcb/Drc.h"
#include "pcb/Eco.h"
#include "pcb/EffectiveRules.h"
#include "pcb/NetIndex.h"
#include "query/Query.h"

namespace viki {

class Pcb3dView; // cmd/Pcb3dView.h — PCB3D's display half (LIB-8)

// View operations a command may request; null hooks are no-ops (headless).
class ViewHook {
public:
    virtual ~ViewHook() = default;
    virtual void zoomExtents() = 0;
    virtual void zoomWindow(const BBox2d& box) { (void)box; }
    // X-mirrored view (CAM "solder side"; BOARDVIEW BOTTOM). View state
    // only — never persisted, no-op headless.
    virtual void setMirroredX(bool on) { (void)on; }
    virtual bool mirroredX() const { return false; }
    // 2D drafting grid, in mm (GRID <mm>). View state only — never persisted
    // in the document, no-op headless. Returns 0 when there is no 2D view.
    virtual void setGridSpacingMm(double mm) { (void)mm; }
    virtual double gridSpacingMm() const { return 0.0; }
    // PCB-A3 — the GRID SNAP toggle (the status bar's GRID button, F7). It has to
    // be reachable without a keyboard: a gesture that snaps to the grid can only
    // be PROVEN against a grid that a headless driver can switch on and off.
    // View state, like the spacing: nothing about it belongs in the document.
    virtual bool setGridSnapEnabled(bool on)
    {
        (void)on;
        return false;
    }
    virtual bool gridSnapEnabled() const { return false; }
    // PCB object-family visibility (PCBVIS tracks|vias|pads|texts|regions).
    // A RENDER filter, not a document edit: nothing is deleted, the digest
    // does not move, and returning `true` here only means "the view owns
    // that state". Kinds are the groups of pcb/ObjectTypes.h.
    virtual bool setObjectKindVisible(const QString& kind, bool on)
    {
        (void)kind;
        (void)on;
        return false;
    }
    virtual bool objectKindVisible(const QString& kind) const
    {
        (void)kind;
        return true;
    }
    // Object snap — the SNAP status-bar toggle. A DRAFTING AID, not a document
    // property: it changes where a click lands, never what the document holds.
    // The routing gesture needs it as a command because "click the pad's centre"
    // is only a reproducible measurement when snap is out of the way (E3's
    // harness drives real clicks through xdotool).
    virtual bool setObjectSnapEnabled(bool on)
    {
        (void)on;
        return false;
    }
    virtual bool objectSnapEnabled() const { return true; }
    // PASSERELLE (t_7076f11d) — bring a named window dock to the front (show +
    // raise). A dock is a VIEW, never a document edit: no transaction, no undo
    // step, nothing persisted. `id` is the dock's stable name ("passerelle").
    // The null hook (CLI, tests) answers false so the command names the absence
    // of a window instead of pretending something happened.
    virtual bool showDock(const QString& id)
    {
        (void)id;
        return false;
    }

};

// Transport for COPYCLIP/CUTCLIP/PASTECLIP payloads. The GUI backs it with
// the system clipboard (QClipboard + the VikiCAD MIME type) so entities move
// between running VikiCAD instances; when no hook is set, the commands fall
// back to a process-local buffer (headless CLI, tests).
class ClipboardHook {
public:
    virtual ~ClipboardHook() = default;
    virtual void setData(const QByteArray& bytes) = 0;
    virtual QByteArray data() const = 0;
};

// E5 — the cross-document VIEW. The GUI owns a companion view (a second canvas
// on the other document: the sheet beside the board); a command only states what
// must be shown, and the view applies it on BOTH sides. Nothing here computes a
// correspondence — the caller resolved it in core/pcb/CrossSelect and hands over
// the result, so the canvas displays and never decides.
//
// Null hook (CLI, tests) = no view: the commands still resolve and report, the
// selection still lands in selection()/crossSelection(), and only the display
// half is absent.
class LinkHook {
public:
    virtual ~LinkHook() = default;
    // The other open document (the companion view's document), or nullptr.
    virtual const Document* linkCompanion() const = 0;
    // Apply an ORDERED designator selection to both views.
    virtual void linkSelect(const QStringList& refs) = 0;
    // Highlight `net` on both sides and print its name on both, with the object
    // counts the CORE resolved (the view shows them, it does not recount).
    virtual void linkNet(const QString& net, int primaryObjects, int companionObjects) = 0;
    // Centre both views on a designator; false when neither view draws it.
    virtual bool linkFocus(const QString& ref) = 0;
};

// Everything a command needs to run, front-end agnostic.
class CommandContext {
public:
    CommandContext(Document& doc, SelectionSet& selection, ViewHook* view = nullptr)
        : m_doc(doc), m_selection(selection), m_view(view) {}

    Document& doc() { return m_doc; }
    SelectionSet& selection() { return m_selection; }
    ViewHook* view() { return m_view; }
    ClipboardHook* clipboard() { return m_clipboard; }
    void setClipboard(ClipboardHook* hook) { m_clipboard = hook; }

    // E5 — the companion view (see LinkHook). Null headless.
    LinkHook* link() { return m_link; }
    void setLink(LinkHook* hook) { m_link = hook; }

    // LIB-8 — PCB3D's display half. Null headless: the command composes and
    // measures, the view is simply absent.
    Pcb3dView* pcb3d() { return m_pcb3d; }
    void setPcb3d(Pcb3dView* hook) { m_pcb3d = hook; }

    // M4 — the filter's session state: the MASK (dimmed + non-editable, shared
    // with the canvas so what the query did is what the user sees) and the
    // favourites/history. Session state on purpose: it dies with the run, and
    // only Document::savedQueries() travels in the .vkd.
    query::MaskState& mask() { return m_queryState.mask; }
    const query::MaskState& mask() const { return m_queryState.mask; }
    query::QueryUiState& queryState() { return m_queryState; }
    const query::QueryUiState& queryState() const { return m_queryState; }

    // M3 — the component-level selection shared by the schematic and the board
    // (SELECTPCB / SELECTSCH). SESSION state on purpose, like the mask: it is
    // the headless counterpart of a cross-select mode, it dies with the run,
    // and nothing about it belongs in the .vkd. The board-side ENTITY ids are
    // mirrored into selection() by the same commands, so the canvas highlights
    // what the cross-selection names.
    pcb::CrossSelection& crossSelection() { return m_crossSelection; }
    const pcb::CrossSelection& crossSelection() const { return m_crossSelection; }

    // E4 — the subject the rules inspector is showing (net / pad / layer). Same
    // kind of state as the mask and the cross-selection: SESSION only, set by
    // `PCBRULE INSPECT`, read by the Board Setup panel, never persisted.
    pcb::RuleInspection& ruleInspection() { return m_ruleInspection; }
    const pcb::RuleInspection& ruleInspection() const { return m_ruleInspection; }

    // PCB-B2 (M10) — the LIVE connectivity index. Session state like the mask
    // and the cross-selection: it is a cache over the document, it dies with the
    // run, and nothing about it belongs in the .vkd. The command (`PCBINDEX`) and
    // the Nets panel read the SAME object, so the tree the user sees and the
    // answer a headless caller reads can never be two different indexes.
    pcb::NetIndex& netIndex() { return m_netIndex; }
    const pcb::NetIndex& netIndex() const { return m_netIndex; }

    // M11 (PCB-B4) — the ECO session: the last `ECODIFF` and the STATUS each of
    // its entries carries. Session state on purpose, like the mask: it is the
    // record of what this run applied or refused, it dies with the run, and the
    // .vkd never sees it.
    pcb::EcoSession& eco() { return m_eco; }
    const pcb::EcoSession& eco() const { return m_eco; }

    // PCB-B2 (M10) — the DRC verdict the DRC panel lists. `PCBDRC` publishes it;
    // the panel only renders it (and a click resolves the ids it carries).
    const pcb::DrcReport& lastDrc() const { return m_lastDrc; }
    const QString& lastDrcSource() const { return m_lastDrcSource; }
    bool hasDrc() const { return m_hasDrc; }
    void setLastDrc(const pcb::DrcReport& report, const QString& source)
    {
        m_lastDrc = report;
        m_lastDrcSource = source;
        m_hasDrc = true;
    }

    // mm per display unit — input parsing multiplies bare numbers by this.
    double unitFactor() const
    {
        return m_doc.displayUnits() == DisplayUnits::Inches ? 25.4 : 1.0;
    }

    // Base point for relative coordinates (@dx,dy) and Distance-by-point.
    Vec2d lastPoint() const { return m_lastPoint; }
    void setLastPoint(const Vec2d& p) { m_lastPoint = p; }

    // Live cursor position (GUI): enables AutoCAD-style direct distance
    // entry — a bare number at a Point prompt lands that far from lastPoint
    // toward the pointer.
    void setPointerHint(const Vec2d& p) { m_pointerHint = p; m_hasPointerHint = true; }
    bool pointerDirection(Vec2d& dirOut) const
    {
        if (!m_hasPointerHint)
            return false;
        const Vec2d d = m_pointerHint - m_lastPoint;
        if (d.lengthSq() < kGeomTol)
            return false;
        dirOut = d.normalized();
        return true;
    }

    // World tolerance for point-driven entity picks (TRIM target, etc.).
    // The GUI sets it from the zoom; headless falls back to a size-relative one.
    void setPickTolerance(double tol) { m_pickTolerance = tol; }
    double pickTolerance() const
    {
        if (m_pickTolerance > 0)
            return m_pickTolerance;
        const BBox2d ext = m_doc.extents();
        return ext.isValid()
                   ? std::max(1e-3, 1e-3 * std::max(ext.width(), ext.height()))
                   : 1e-3;
    }

    // Messages surfaced to the user (command bar history / CLI output).
    void info(const QString& msg) { m_messages.push_back(msg); }
    const std::vector<QString>& messages() const { return m_messages; }
    void clearMessages() { m_messages.clear(); }

    // Transient result overlay (world mm) — e.g. the MINDIST witness line.
    // Drawn by the GUI canvas on top of the document until the next command
    // starts (the processor clears it); ignored headless.
    void setOverlay(PrimitiveList l) { m_overlay = std::move(l); }
    const PrimitiveList& overlay() const { return m_overlay; }
    void clearOverlay() { m_overlay = PrimitiveList{}; }

private:
    Document& m_doc;
    SelectionSet& m_selection;
    ViewHook* m_view;
    ClipboardHook* m_clipboard = nullptr;
    LinkHook* m_link = nullptr;
    Pcb3dView* m_pcb3d = nullptr; // LIB-8: PCB3D's display half (null headless)
    PrimitiveList m_overlay;
    Vec2d m_lastPoint;
    Vec2d m_pointerHint;
    bool m_hasPointerHint = false;
    double m_pickTolerance = 0.0;
    std::vector<QString> m_messages;
    query::QueryUiState m_queryState; // M4: mask + favourites/history
    pcb::CrossSelection m_crossSelection; // M3: the ordered schematic↔board selection
    pcb::RuleInspection m_ruleInspection; // E4: what the rules inspector is showing
    pcb::NetIndex m_netIndex;             // PCB-B2: the live connectivity index
    pcb::EcoSession m_eco;                // M11: the last ECODIFF and its statuses
    pcb::DrcReport m_lastDrc;             // PCB-B2: what PCBDRC last reported
    QString m_lastDrcSource;
    bool m_hasDrc = false;
};

} // namespace viki
