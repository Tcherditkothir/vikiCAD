#pragma once

#include <QPointF>
#include <QSize>

#include "geom/BBox2d.h"

namespace viki {

// World (mm, y up) <-> screen (px, y down) mapping. Optional X mirror =
// the CAM "solder side" view (BOARDVIEW BOTTOM): the world is flipped
// left/right around the view center; picking, snapping and zoom all keep
// working because every mapping goes through the same two functions.
class Camera2d {
public:
    double scale() const { return m_scale; } // px per mm
    Vec2d center() const { return m_center; }
    // t_f8cdf536 — the CAMERA is per-document state now that several documents
    // share one canvas: a tab hands back the centre and the scale it left, so
    // switching tabs does not re-frame the drawing under the reader.
    void setCenter(const Vec2d& c) { m_center = c; }
    void setScale(double s) { m_scale = std::clamp(s, 1e-6, 1e6); }
    void setViewport(const QSize& sizePx) { m_viewport = sizePx; }
    bool mirroredX() const { return m_mirrorX; }
    void setMirroredX(bool on) { m_mirrorX = on; }

    QPointF worldToScreen(const Vec2d& w) const
    {
        const double sx = (w.x - m_center.x) * m_scale;
        return {m_viewport.width() * 0.5 + (m_mirrorX ? -sx : sx),
                m_viewport.height() * 0.5 - (w.y - m_center.y) * m_scale};
    }
    Vec2d screenToWorld(const QPointF& s) const
    {
        const double dx = (s.x() - m_viewport.width() * 0.5) / m_scale;
        return {m_center.x + (m_mirrorX ? -dx : dx),
                m_center.y - (s.y() - m_viewport.height() * 0.5) / m_scale};
    }
    double pixelsToWorld(double px) const { return px / m_scale; }

    void panPixels(const QPointF& deltaPx)
    {
        m_center.x -= (m_mirrorX ? -deltaPx.x() : deltaPx.x()) / m_scale;
        m_center.y += deltaPx.y() / m_scale;
    }
    // Zoom by `factor`, keeping the world point under `anchorPx` fixed.
    void zoomAt(const QPointF& anchorPx, double factor)
    {
        const Vec2d before = screenToWorld(anchorPx);
        m_scale = std::clamp(m_scale * factor, 1e-6, 1e6);
        const Vec2d after = screenToWorld(anchorPx);
        m_center += before - after;
    }
    void zoomExtents(const BBox2d& box)
    {
        if (!box.isValid() || m_viewport.isEmpty()) {
            m_center = {};
            m_scale = 4.0;
            return;
        }
        m_center = box.center();
        const double w = std::max(box.width(), 1e-6);
        const double h = std::max(box.height(), 1e-6);
        m_scale = 0.9 * std::min(m_viewport.width() / w, m_viewport.height() / h);
        m_scale = std::clamp(m_scale, 1e-6, 1e6);
    }

private:
    Vec2d m_center;
    double m_scale = 4.0; // sensible startup: ~250 mm across a 1000 px window
    QSize m_viewport{1, 1};
    bool m_mirrorX = false;
};

} // namespace viki
