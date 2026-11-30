#include "HitTest.h"

#include "geom/GeomUtil.h"

namespace viki {
namespace hittest {
namespace {

// Flatten with a tolerance tied to the pick tolerance so curve error stays
// far below what a user can perceive.
PrimitiveList flatten(const Document& doc, const Entity& e, double chordTol)
{
    RenderContext ctx;
    ctx.chordTolerance = chordTol;
    ctx.doc = &doc;
    ctx.forHitTest = true;
    PrimitiveList list;
    e.buildPrimitives(ctx, list);
    return list;
}

// Even-odd containment for a closed, FILLED stroke (a pad, a solid hatch, an
// arrowhead, a text's pick box).
bool insideClosedPolygon(const std::vector<Vec2d>& pts, const Vec2d& p)
{
    bool in = false;
    const size_t n = pts.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const Vec2d& a = pts[i];
        const Vec2d& b = pts[j];
        if (((a.y > p.y) != (b.y > p.y)) &&
            (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x))
            in = !in;
    }
    return in;
}

// A copper flash is picked from its INTERIOR, not only from its rim: a round pad
// is a disc and the distance to its outline is not zero at its centre. Measured
// on S5M0PCBA1 at the fitted zoom (8.7 px/mm, 6 px tolerance = 0.69 mm): clicking
// the middle of a C1 pad selected nothing, while "click a pad to light its net"
// is E5's everyday gesture. Only BOARD copper gets this rule — a CAD circle or
// rectangle is still picked by its outline, which is what a draughtsman expects.
bool solidCopper(const Entity& e)
{
    const QString role = e.extra().value(QStringLiteral("pcb.role")).toString();
    return role == QLatin1String("pad") || role == QLatin1String("fill")
           || role == QLatin1String("region");
}

bool isPad(const Entity& e)
{
    return e.extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("pad");
}

double distanceToPrimitives(const PrimitiveList& list, const Vec2d& p, bool solidInterior)
{
    double best = std::numeric_limits<double>::max();
    for (const StrokePrimitive& s : list.strokes) {
        const size_t n = s.points.size();
        for (size_t i = 0; i + 1 < n; ++i)
            best = std::min(best, distanceToSegment(p, s.points[i], s.points[i + 1]));
        if (s.closed && n > 1)
            best = std::min(best, distanceToSegment(p, s.points[n - 1], s.points[0]));
        // A FILLED closed shape is picked from its INTERIOR too: a pad is a
        // disc, and the distance to its rim is not zero at its centre. Measured
        // on S5M0PCBA1 at the fitted zoom: clicking the middle of a C1 pad
        // selected nothing, while E5's everyday gesture is "click a pad to light
        // its net" — the rim-only rule made the gesture impossible on any pad
        // wider than the tolerance.
        // Closed is either the flag (a circle) or an explicitly closed vertex
        // ring: PolylineEntity emits `closed = false` and APPENDS the closing
        // segment, so a rectangular/oval pad's ring ends where it started.
        const Vec2d d0 = s.points.front() - s.points.back();
        const bool ring = s.closed || (n >= 3 && d0.lengthSq() <= 1e-18);
        if ((s.filled || solidInterior) && ring && n >= 3 && insideClosedPolygon(s.points, p))
            best = 0.0;
    }
    return best;
}

bool segmentIntersectsBox(const Vec2d& a, const Vec2d& b, const BBox2d& box)
{
    if (box.contains(a) || box.contains(b))
        return true;
    if (!BBox2d(a, b).intersects(box))
        return false;
    // Test against the four box edges via signed areas.
    const Vec2d c1 = box.min;
    const Vec2d c2{box.max.x, box.min.y};
    const Vec2d c3 = box.max;
    const Vec2d c4{box.min.x, box.max.y};
    const auto crosses = [&](const Vec2d& p, const Vec2d& q) {
        const double d1 = (b - a).cross(p - a);
        const double d2 = (b - a).cross(q - a);
        const double d3 = (q - p).cross(a - p);
        const double d4 = (q - p).cross(b - p);
        return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
    };
    return crosses(c1, c2) || crosses(c2, c3) || crosses(c3, c4) || crosses(c4, c1);
}

bool primitivesTouchBox(const PrimitiveList& list, const BBox2d& box)
{
    for (const StrokePrimitive& s : list.strokes) {
        const size_t n = s.points.size();
        for (size_t i = 0; i + 1 < n; ++i)
            if (segmentIntersectsBox(s.points[i], s.points[i + 1], box))
                return true;
        if (s.closed && n > 1 && segmentIntersectsBox(s.points[n - 1], s.points[0], box))
            return true;
    }
    return false;
}

} // namespace

EntityId pick(const Document& doc, const Vec2d& point, double tolerance)
{
    EntityId best = kInvalidEntityId;
    double bestDist = tolerance;
    bool bestIsPad = false;
    // Later in draw order wins ties (matches what the user sees on top) — EXCEPT
    // that a PAD beats anything it ties with: a pad is the terminal a draughtsman
    // clicks, and on a real board a net-less track or a pour ring crosses the pad
    // centre (measured on S5M0PCBA1: the centre of C1's V_batt pad picked a
    // net-less track, so "click the pad, light the net" lit nothing).
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || !doc.entityBounds(*e).inflated(tolerance).contains(point))
            continue;
        const double d = distanceToPrimitives(flatten(doc, *e, tolerance * 0.1), point,
                                              solidCopper(*e));
        if (d > bestDist + 1e-9)
            continue;
        const bool pad = isPad(*e);
        const bool closer = best == kInvalidEntityId || d < bestDist - 1e-9;
        if (closer || pad || !bestIsPad) {
            best = id;
            bestDist = std::min(d, bestDist);
            bestIsPad = pad;
        }
    }
    return best;
}

std::vector<EntityId> window(const Document& doc, const BBox2d& box)
{
    std::vector<EntityId> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        // Geometry ⊆ bounds, so bounds inside the box means fully inside.
        if (e && box.contains(doc.entityBounds(*e)))
            out.push_back(id);
    }
    return out;
}

std::vector<EntityId> crossing(const Document& doc, const BBox2d& box)
{
    std::vector<EntityId> out;
    const double tol = std::max(box.width(), box.height()) * 1e-4;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (box.contains(doc.entityBounds(*e)) ||
            primitivesTouchBox(flatten(doc, *e, tol), box))
            out.push_back(id);
    }
    return out;
}

} // namespace hittest
} // namespace viki
