#pragma once

#include <functional>
#include <optional>
#include <set>
#include <vector>

#include <QElapsedTimer>
#include <QPixmap>
#include <QWidget>

#include "Camera2d.h"
#include "cmd/CommandProcessor.h"
#include "pcb/CrossSelect.h"
#include "pcb/Drag.h"
#include "pcb/Ratsnest.h"
#include "sch/Drag.h"
#include "query/Mask.h"
#include "snap/SnapEngine.h"

class QTimer;

namespace viki {

// The 2D drafting viewport: static pixmap of committed entities + dynamic
// overlay (crosshair, command preview, selection, rubber band, snap glyph).
// Also the GUI's ViewHook (ZOOM Extents etc.).
class CanvasWidget : public QWidget, public ViewHook {
    Q_OBJECT
public:
    explicit CanvasWidget(QWidget* parent = nullptr);

    // MainWindow wires (and re-wires on file open) the working set.
    void attach(Document* doc, CommandProcessor* processor, SelectionSet* selection);
    void markDocumentDirty();

    // ViewHook
    void zoomExtents() override;
    void zoomWindow(const BBox2d& box) override;
    void setMirroredX(bool on) override;
    bool mirroredX() const override { return m_camera.mirroredX(); }
    // GRID: drafting grid spacing in mm (view state, never persisted).
    void setGridSpacingMm(double mm) override;
    double gridSpacingMm() const override { return m_gridSpacing; }
    // PCBVIS: object-family visibility (pcb/ObjectTypes.h groups). A RENDER
    // filter: hidden families are not painted AND not pickable.
    bool setObjectKindVisible(const QString& kind, bool on) override;
    bool objectKindVisible(const QString& kind) const override;
    // SNAP ON|OFF: the status-bar toggle, reachable headlessly.
    bool setObjectSnapEnabled(bool on) override
    {
        m_snapSettings.enabled = on;
        update();
        return true;
    }
    bool objectSnapEnabled() const override { return m_snapSettings.enabled; }
    // PASSERELLE (t_7076f11d) — the docks belong to the WINDOW, not the canvas:
    // the command asks here (ViewHook) and the canvas forwards to the handler
    // MainWindow installed, so `PASSERELLE` reaches the same slot as the menu
    // toggle and the status-bar button. No handler = false (a bare canvas).
    void setDockHandler(std::function<bool(const QString&)> handler)
    {
        m_dockHandler = std::move(handler);
    }
    bool showDock(const QString& id) override
    {
        return m_dockHandler ? m_dockHandler(id) : false;
    }

    // PCB-A1 — the RATSNEST, painted as thin lines over the board: the
    // connections a net still misses. It is NOT an entity, so it is never
    // pickable (PCBPICK / pickTopmost cannot return it) and it never enters
    // contentImage() — a clean capture stays geometry-only, which is what the
    // gerber comparison needs.
    void setRatsnestVisible(bool on);
    bool ratsnestVisible() const { return m_ratsnestVisible; }
    // E5 — a highlighted net takes the whole stage: its connections are the only
    // ratsnest painted while it is highlighted, exactly as the rest of the board
    // is dimmed around a highlighted net. Empty = no net highlighted.
    void setHighlightedNet(const QString& net);
    QString highlightedNet() const { return m_highlightNet; }
    // The last computed answer, for the status bar / an IPC proof. Recomputed
    // from the document when it changed; never cached across edits.
    const pcb::RatsnestReport& ratsnest();

    // Sketch-on-face reference outline (world 2D, in the sketch plane frame).
    void setSketchReference(std::vector<std::vector<Vec2d>> loops);
    void clearSketchReference() { m_sketchRef.clear(); update(); }
    // Sketch isolation WITHOUT a face outline (sketch on a bare world plane):
    // the canvas shows only the active sketch's entities, exactly like the
    // face-sketch isolation. Dropped by MainWindow when the sketch closes.
    void setSketchIsolation(bool on);

    // M4 — the query MASK. Masked objects are painted ATTENUATED and are not
    // selectable: the mask is a state, not a filter hint (query/Mask.h). The
    // pointer belongs to the CommandContext; the canvas only reads it.
    void setMask(const query::MaskState* mask) { m_mask = mask; update(); }

    // E2 — the object under the cursor. The status bar names it (type, layer,
    // net, component) so a board is readable without clicking, exactly as a CAM
    // tool shows the object it will act on. The pick uses the documented
    // LIB-14 — map a GLOBAL pixel to the canvas's WORLD (mm) coordinates. A
    // drag release carries a screen position; the command that places the row
    // needs a world point. One conversion, shared by the mouse drop and the
    // headless verb, so the two cannot round differently.
    Vec2d globalToWorld(const QPointF& globalPos) const
    {
        return m_camera.screenToWorld(QPointF(globalPos.x() - x(),
                                              globalPos.y() - y()));
    }

    // priority (render/HitTest.h): top of the layer stack first.
    EntityId hoveredEntity() const { return m_hover; }
    // The pick stack at a WORLD point, with the reason for each candidate — the
    // headless face of a click (`query pick`), so a proof can say why an object
    // was chosen instead of pointing at the answer.
    QJsonObject pickJson(double x, double y) const;
    // The canvas's own pick tolerance, in world units (6 px at the current zoom).
    double pickToleranceWorld() const { return pickTolerance(); }

    // Overlay-free render of the committed document (no grid, no UCS icon,
    // no crosshair/snap/selection decorations): what the IPC screenshot verb
    // saves when asked for a clean capture, so image diffs against reference
    // renderers (gerbv) compare GEOMETRY only. Never used by paintEvent —
    // the interactive render is untouched.
    QImage contentImage();

    // E5 — the caption painted over the canvas (side, file, highlighted net, the
    // link gap). The companion view of the schematic↔PCB link owns no dock: what
    // it is showing has to be readable IN the picture, so a screenshot carries
    // it. `warn` draws the second line in the alert colour (a named gap).
    void setCaption(const QString& title, const QString& detail = QString(),
                    bool warn = false);
    QString captionTitle() const { return m_caption1; }
    QString captionDetail() const { return m_caption2; }
    // E5 — a companion canvas shows the other side of a link and never edits it:
    // no grips, no repeat-last, clicks only select.
    void setReadOnly(bool on) { m_readOnly = on; update(); }
    bool readOnly() const { return m_readOnly; }

    // E5 — the click gesture at a WORLD point, for the IPC `pick2d` verb: the
    // same hit test, the same selection rules and the same `clicked()` signal as
    // a real press/release, so a headless driver exercises the real path instead
    // of reaching into the selection set.
    void simulateClick(const Vec2d& world, bool keepExisting);
    // The double-click gesture: select what is under the point, then ask for the
    // entity editor — which, with a companion view open, is the cross-navigation
    // ("show me this part on the other side").
    void simulateDoubleClick(const Vec2d& world);

    // PCB-A3 — the DRAG gesture at two world points, for the IPC `drag2d` verb and
    // for `query ui`: press at `from`, move to `to`, release. Same three steps a
    // hand makes (mousePressEvent → mouseMoveEvent → mouseReleaseEvent), so a
    // headless driver exercises the real gesture instead of editing the document.
    // `snapGrid` applies the canvas's grid snap to the DELTA, as the toggle does.
    // Returns false when nothing draggable was under `from`.
    bool simulateDrag(const Vec2d& from, const Vec2d& to, bool snapGrid = false);
    bool dragActive() const { return m_drag.active; }
    // What the gesture is doing right now, and what the last one did — published
    // by `query ui` under "drag" / "lastDrag" so a proof can read the object that
    // was grabbed, the preview, and the transaction the release opened.
    QJsonObject dragJson() const;
    QJsonObject lastDragJson() const { return m_lastDrag; }
    // SCHEMA drag: the gesture as `query ui` publishes it, live and after the
    // release ({kind,target,delta,refused}), so a headless harness can prove the
    // move, the single undo and the named refusal without scraping a picture.
    QJsonObject schDragJson() const;
    QJsonObject lastSchDragJson() const { return m_lastSchDrag; }
    // PCB-UX1 — what the ratsnest cost and what it is showing, published by
    // `query ui` under "ratsnest": the edges painted, whether the answer is the
    // PREVIEW of a pending placement, and the cost of the last refresh. A claim
    // about "live" is a number, and the number comes from the real window.
    //   {"visible","edges","nets","incomplete","digest","preview",
    //    "micros","netsRecomputed","netsTotal","rescan","pending"}
    QJsonObject ratsnestJson();
    // Union of the bounds of the selected entities (invalid when empty).
    BBox2d selectionBounds() const;
    // The pick tolerance a click uses, to world units — so a headless driver can
    // ask the same hit test the gesture uses (`query pick X Y`).
    double pixelsToWorld(double px) const { return m_camera.pixelsToWorld(px); }

    // The world->screen mapping, for a HEADLESS DRIVER (the ergonomics harness of
    // docs/SPEC-ergonomie-schema.md): an agent that measures real gestures has to
    // know where a world point lands in screen pixels, and the answer depends on
    // the canvas rect (docks eat width) and the zoom. Read-only; no side effect.
    //   {"canvas":{"x","y","w","h"},"center":{"x","y"},"pixels_per_mm","mirror_x"}
    // x/y are GLOBAL pixels (root window), so an X11 driver can click them.
    QJsonObject viewMapJson() const;

    // t_f8cdf536 — the framing, per document. Several documents share this one
    // canvas, so the tab that is being left hands its camera over and the tab
    // that comes back gets it back. Without this, every switch re-frames
    // (zoomExtents) and the reader loses the place they were working at — the
    // visible defect the card names.
    Vec2d cameraCenter() const { return m_camera.center(); }
    double cameraScale() const { return m_camera.scale(); }
    void setCamera(const Vec2d& center, double scale)
    {
        m_camera.setViewport(size());
        m_camera.setCenter(center);
        m_camera.setScale(scale);
        markDocumentDirty();
    }

    // The render latency an agent has to be able to cite (E1): rebuilds the
    // committed-entity layer at the CURRENT camera — exactly the work a zoom
    // or a layer-visibility toggle costs — and reports how long it took, how
    // many objects survived culling, and what the view is showing. Forcing
    // the rebuild (instead of reading the last paint event) is what makes the
    // number deterministic: a query never races the event loop.
    //   {"renderMs","objects","scale","gridMm","hiddenTypes":[...],"layerCount"}
    QJsonObject renderStatsJson();

    // Input-mode toggles (status bar buttons).
    SnapSettings& snapSettings() { return m_snapSettings; }
    void setOrtho(bool on) { m_ortho = on; }
    void setPolar(bool on) { m_polar = on; }
    void setGridSnap(bool on) { m_gridSnap = on; markDocumentDirty(); }
    bool ortho() const { return m_ortho; }
    bool polar() const { return m_polar; }
    bool gridSnap() const { return m_gridSnap; }
    // PCB-A3 — the GRID SNAP toggle through the ViewHook, so `GRIDSNAP ON` reaches
    // the same state the status bar button and F7 set.
    bool setGridSnapEnabled(bool on) override
    {
        setGridSnap(on);
        return true;
    }
    bool gridSnapEnabled() const override { return m_gridSnap; }

signals:
    // Emitted after any input reached the command processor or the selection
    // changed — MainWindow refreshes the prompt/history from this.
    void interaction();
    // World-coordinates cursor position for the status readout.
    void cursorMoved(double x, double y);
    // Right-click on empty space (no active command) — repeat last command.
    void repeatLastRequested();
    // Double-click on an entity — request an inline editor (text edit dialog).
    void editEntityRequested(EntityId id);
    // Printable key typed on the canvas — route to the command bar
    // (the AutoCAD "just start typing" workflow).
    void typed(const QString& text);
    // E2 — the object under the cursor changed (0 = nothing). MainWindow writes
    // its type/layer/net/component into the status bar.
    void hoverChanged(EntityId id);
    // E5 — a USER click changed the selection (press/release, rubber band, or the
    // IPC `pick2d` gesture). MainWindow turns it into a cross-selection; only a
    // gesture emits this, never a programmatic selection change.
    void clicked();
    // E6 — a keymap action asked for a COMMAND (the context menu, the Route menu
    // when it is clicked outside a gesture). MainWindow owns the routing of a
    // command line, so the canvas asks instead of submitting behind its back.
    void commandRequested(const QString& line);

public:
    // E6 — run one routing-gesture action by its keymap id ("pcb.route.back").
    // Public because the Route menu entries and the context menu are the same
    // actions as the keys: one behaviour, three ways to reach it. Returns true when
    // the action was fed to the active route.
    bool routeGestureAction(const QString& action);

protected:
    void paintEvent(QPaintEvent* event) override;
    // QWidget::event() hands Tab to the FOCUS CHAIN before keyPressEvent ever runs,
    // so a routing key that IS Tab — Altium's properties panel, and the gloss scope
    // after Ctrl+Shift+G — would never reach the canvas. While a route runs the
    // keymap is asked first; outside a route Tab keeps navigating focus as usual.
    bool event(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    // A right CLICK is Enter here (the AutoCAD contract S3.3/E3 tests). The context
    // menu is therefore reached the Windows way — the Menu key / Shift+F10 — and it
    // lists the keymap's bindings for where you are, chords included.
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    void rebuildStaticLayer();
    // The committed entities, painted in strict document draw order (the
    // shared body of rebuildStaticLayer and contentImage).
    void paintDocument(QPainter& painter);
    // Layers that need offscreen composition — clear-polarity (LPC) Gerber
    // layers (dark paints, clear erases via CompositionMode_Clear) and
    // translucent layers (alpha < 100, applied as opacity at blit time) —
    // are composed in a transparent ARGB image then blitted in one go, so
    // LPC only punches holes in its OWN layer and alpha fades the layer as
    // a WHOLE (overlaps inside the layer do not darken).
    void composeLayer(QPainter& target, int64_t layerId, RenderContext& ctx);
    void drawGrid(QPainter& painter) const;
    void drawPrimitives(QPainter& painter, const PrimitiveList& list,
                        const QColor& overrideColor = QColor()) const;
    void drawSnapGlyph(QPainter& painter) const;
    void drawCaption(QPainter& painter) const;
    // E5 — the click selection, shared by the mouse path and simulateClick().
    void clickSelect(const Vec2d& world, bool keepExisting);
    void handleLeftClick(const Vec2d& world, Qt::KeyboardModifiers mods);
    void finishRubberBand(const QPointF& releasePos, Qt::KeyboardModifiers mods);
    // E6 — the keymap, read at the moment the key arrives: the canonical chord of the
    // event, then the routing action that chord is bound to. The canvas never names a
    // key combination; it asks the table.
    QString eventChord(const QKeyEvent* event) const;
    bool handleKeymapKey(QKeyEvent* event);
    void showRouteLayerMenu();
    // Object snap → ortho/polar → grid, in that order.
    Vec2d effectivePoint(const Vec2d& cursorWorld);
    bool commandWantsPoint() const;
    double pickTolerance() const { return m_camera.pixelsToWorld(6.0); }
    // PCBVIS: is this entity's object family hidden by the view filter?
    bool kindHidden(const Entity& e) const;
    bool entityHidden(EntityId id) const;

    Document* m_doc = nullptr;
    CommandProcessor* m_processor = nullptr;
    SelectionSet* m_selection = nullptr;

    Camera2d m_camera;
    QPixmap m_staticLayer;
    bool m_staticDirty = true;

    SnapSettings m_snapSettings;
    std::function<bool(const QString&)> m_dockHandler; // PASSERELLE: window docks
    bool m_ortho = false;
    bool m_polar = false;
    bool m_gridSnap = false;
    double m_gridSpacing = 10.0; // mm
    std::optional<SnapResult> m_activeSnap;
    Vec2d m_effectiveCursor;
    std::vector<std::vector<Vec2d>> m_sketchRef; // face outline while sketching
    bool m_sketchIsolate = false; // plane sketch: isolate without an outline
    const query::MaskState* m_mask = nullptr; // M4: dim + non-editable objects

    // Grip editing (selection, no active command).
    struct GripDrag {
        bool active = false;
        EntityId id = kInvalidEntityId;
        int index = -1;
    };
    GripDrag m_grip;
    std::optional<std::pair<EntityId, int>> gripAt(const QPointF& px) const;
    void drawGrips(QPainter& p) const;

    // PCB-A3 — the object DRAG (component / track segment / track end). The rule
    // and the plan live in pcb/Drag.h; the canvas owns only the gesture: what was
    // grabbed, the preview it paints, and the release that writes it in ONE
    // transaction. A press that never moves is a click, not a drag.
    struct ObjectDrag {
        bool active = false;
        bool moved = false;        // the pointer travelled: otherwise it is a click
        bool sheet = false;        // sideOf(*m_doc) == Sheet: the SCHEMATIC rule
        pcb::DragKind kind = pcb::DragKind::None;
        pcb::DragTarget target;    // what was grabbed (pcb::dragTargetAt)
        pcb::DragPlan plan;        // the plan the release will write (the preview)
        // The SAME lifecycle on a sheet: one press/move/release, one shared
        // rule (sch/Drag.h). The preview is painted from THIS plan, and the
        // release writes exactly these items in ONE transaction.
        sch::SheetDragTarget schTarget;
        sch::SheetDragPlan schPlan;
        Vec2d from;                // where it was grabbed (world)
        Vec2d to;                  // where the pointer is (world, snapped)
        Vec2d delta;               // the translation, grid-snapped when the toggle is on
        QPointF pressPx;           // the press, in pixels: the 4 px click threshold
    };
    ObjectDrag m_drag;
    QJsonObject m_lastDrag;        // the report of the last applied drag
    // The sheet gesture's report, published by `query ui` under "schDrag":
    // {kind,target,delta,refused}, the headless proof of the card.
    QJsonObject m_lastSchDrag;
    // `stretch` is Shift: arm the track END under the pointer rather than what the
    // click would have grabbed (PCB-20, pcb::DragIntent).
    bool beginObjectDrag(const Vec2d& world, const QPointF& px, bool stretch = false);
    void updateObjectDrag();
    // Writes the drag (one transaction) or drops it. The message a hand sees goes
    // to the command history, exactly as a typed command's does.
    void finishObjectDrag(bool commit);
    void finishSchDrag(const ObjectDrag& d, bool commit);
    void drawDragPreview(QPainter& p) const;
    void drawSchDragPreview(QPainter& p) const;
    // The plan for the current pointer, computed from the shared rule (pcb/Drag.h)
    // with the delta this canvas's snap state produces.
    pcb::DragPlan dragPlanFor(const Vec2d& from, const Vec2d& to) const;
    // The SAME on a sheet: the pure sch::planSheetDrag, with the destination
    // already snapped by updateObjectDrag (snapQuery BEFORE the grid), so the
    // preview and the release are one truth.
    sch::SheetDragPlan schDragPlanFor(const Vec2d& from, const Vec2d& to) const;

    QPointF m_cursorPx;
    bool m_panning = false;
    QPointF m_panLast;
    // Space-to-pan (AutoCAD): Space arms panning while idle; a drag pans, a
    // tap (press+release without dragging) still repeats the last command.
    bool m_spacePan = false;
    bool m_spacePanned = false;
    bool m_rubberBand = false;
    QPointF m_rubberStart;

    // E1 render accounting — what renderStatsJson() reports.
    std::set<QString> m_hiddenKinds; // PCBVIS: hidden object families
    int m_lastPainted = 0;           // entities that survived culling
    double m_lastRebuildMs = 0.0;

    // E2 — the object under the cursor, and the pick stack that produced it.
    EntityId m_hover = kInvalidEntityId;
    void updateHover(const Vec2d& world);
public:
    // The object a click at `world` would take: the first candidate of the pick
    // stack that is actually reachable (family shown, layer unlocked, not
    // masked). One function, so hover, click and `query pick` cannot disagree.
    EntityId topPickable(const Vec2d& world) const;

private:
    // E5 caption (two lines: what this view IS, then what it is showing).
    QString m_caption1;
    QString m_caption2;
    bool m_captionWarn = false;
    bool m_readOnly = false;

    // PCB-A1 / PCB-UX1 — the ratsnest. Recomputed when the document changes (the
    // change listener already calls markDocumentDirty), never on every repaint;
    // the cache behind it only redoes the nets whose copper moved, so the refresh
    // after a gesture is not the 38–145 ms a full recompute costs (docs/DEVLOG.md).
    void drawRatsnest(QPainter& painter);
    void drawRatsnestReport(QPainter& painter, const pcb::RatsnestReport& rep);
    bool m_ratsnestVisible = true;
    QString m_highlightNet;
    bool m_ratsnestDirty = true;
    pcb::RatsnestCache m_ratsnestCache;

    // PCB-UX1 — the ratsnest of the PENDING placement. While the hand drags a
    // part, the document still holds the old geometry, so the committed answer
    // would end its lines where the part used to be. The preview is recomputed on
    // the plan the release will write, on a PAUSE timer (a gesture paints at the
    // pointer's rate; the ratsnest is not asked to pay for every pixel), and it is
    // dropped the moment the gesture ends — where the committed answer takes over.
    void refreshDragRatsnest();
    void dropDragRatsnest();
    const pcb::RatsnestReport& shownRatsnest();
    QTimer* m_ratsnestTimer = nullptr;
    pcb::RatsnestReport m_previewRatsnest;
    bool m_previewValid = false;
    pcb::RatsnestReport m_emptyRatsnest;
};

} // namespace viki
