#pragma once

#include <optional>
#include <set>
#include <vector>

#include <QElapsedTimer>
#include <QPixmap>
#include <QWidget>

#include "Camera2d.h"
#include "cmd/CommandProcessor.h"
#include "query/Mask.h"
#include "snap/SnapEngine.h"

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

    // The world->screen mapping, for a HEADLESS DRIVER (the ergonomics harness of
    // docs/SPEC-ergonomie-schema.md): an agent that measures real gestures has to
    // know where a world point lands in screen pixels, and the answer depends on
    // the canvas rect (docks eat width) and the zoom. Read-only; no side effect.
    //   {"canvas":{"x","y","w","h"},"center":{"x","y"},"pixels_per_mm","mirror_x"}
    // x/y are GLOBAL pixels (root window), so an X11 driver can click them.
    QJsonObject viewMapJson() const;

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

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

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
    void handleLeftClick(const Vec2d& world, Qt::KeyboardModifiers mods);
    void finishRubberBand(const QPointF& releasePos, Qt::KeyboardModifiers mods);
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
    // The object a click at `world` would take: the first candidate of the pick
    // stack that is actually reachable (family shown, layer unlocked, not
    // masked). One function, so hover, click and `query pick` cannot disagree.
    EntityId topPickable(const Vec2d& world) const;
};

} // namespace viki
