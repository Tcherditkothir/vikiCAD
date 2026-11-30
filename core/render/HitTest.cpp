#include "HitTest.h"

#include <algorithm>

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

double distanceToPrimitives(const PrimitiveList& list, const Vec2d& p)
{
    double best = std::numeric_limits<double>::max();
    for (const StrokePrimitive& s : list.strokes) {
        const size_t n = s.points.size();
        for (size_t i = 0; i + 1 < n; ++i)
            best = std::min(best, distanceToSegment(p, s.points[i], s.points[i + 1]));
        if (s.closed && n > 1)
            best = std::min(best, distanceToSegment(p, s.points[n - 1], s.points[0]));
    }
    return best;
}

// E2 — a board's pad, via, fill and region are SOLID AREAS, not wires. Clicking
// the middle of a 1.5 mm pad must select that pad, and with the stroke-only
// distance above it hit nothing at all (the nearest outline is 0.75 mm away,
// far outside any pick tolerance). The test is even-odd over every closed
// contour of the flattened geometry, so it works for a polygonal pad, an
// approximated circle and a via ring alike.
//
// A contour counts as closed EITHER because the stroke says so (a full ellipse,
// a closed spline) OR because it comes back to its first point: a closed
// PolylineEntity flattens the closing segment explicitly and leaves
// `closed = false` so that the last bulge renders (EntitiesEx.cpp), so the flag
// alone would miss every polygonal pad — the very case this rule exists for.
bool insideClosedStrokes(const PrimitiveList& list, const Vec2d& p)
{
    auto inside = [&](const std::vector<Vec2d>& pts) {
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
    };
    for (const StrokePrimitive& s : list.strokes) {
        if (s.points.size() < 3)
            continue;
        const bool returnsToStart =
            (s.points.front() - s.points.back()).lengthSq() < 1e-18;
        if (!s.closed && !returnsToStart)
            continue;
        if (inside(s.points))
            return true;
    }
    return false;
}

// Which entities behave as filled copper. The role vocabulary is the reader's
// (S5): a `pad`, a `via`, a `fill` (polygon pour fill) and a `region`. A track,
// an arc and every drawing object keep the stroke semantics — a wire is
// selected by its line, not by the area it encloses.
bool isSolidArea(const Entity& e)
{
    const QString role = e.extra().value(QStringLiteral("pcb.role")).toString();
    return role == QLatin1String("pad") || role == QLatin1String("via") ||
           role == QLatin1String("fill") || role == QLatin1String("region");
}

// How `e` claims the point `p`: the distance to its nearest stroke, and whether
// `p` is merely INSIDE a solid board area. The two are different claims — a line
// drawn exactly under the cursor is more specific than "somewhere inside this
// pour" — and the priority order below ranks them separately.
struct HitMeasure {
    double distance = std::numeric_limits<double>::max();
    bool contained = false;
};

HitMeasure measureHit(const Document& doc, const Entity& e, const Vec2d& p, double tolerance)
{
    const PrimitiveList list = flatten(doc, e, tolerance * 0.1);
    HitMeasure m;
    if (isSolidArea(e) && insideClosedStrokes(list, p)) {
        m.distance = 0.0;
        m.contained = true;
        return m;
    }
    m.distance = distanceToPrimitives(list, p);
    return m;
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
    bool bestContained = false;
    double bestDist = tolerance;
    // Later in draw order wins ties (matches what the user sees on top), and a
    // stroke hit beats an area containment of the same layer — the same order
    // pickStack applies, so the two functions can never disagree on a tie.
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || !doc.entityBounds(*e).inflated(tolerance).contains(point))
            continue;
        const HitMeasure m = measureHit(doc, *e, point, tolerance);
        if (m.distance > tolerance)
            continue;
        if (best != kInvalidEntityId) {
            if (m.contained && !bestContained)
                continue;
            if (m.contained == bestContained && m.distance > bestDist)
                continue;
        }
        bestDist = m.distance;
        bestContained = m.contained;
        best = id;
    }
    return best;
}

std::vector<PickHit> pickStack(const Document& doc, const Vec2d& point, double tolerance)
{
    std::vector<PickHit> hits;
    const std::vector<EntityId>& order = doc.drawOrder();
    for (int index = 0; index < int(order.size()); ++index) {
        const EntityId id = order[size_t(index)];
        const Entity* e = doc.entity(id);
        if (!e || !doc.entityBounds(*e).inflated(tolerance).contains(point))
            continue;
        const HitMeasure m = measureHit(doc, *e, point, tolerance);
        if (m.distance > tolerance)
            continue;
        const Layer* layer = doc.layer(e->layerId());
        hits.push_back(PickHit{id, layer ? layer->rank : 0, m.distance, index, m.contained});
    }
    // The documented priority: layer rank (top of the stack) first, then the
    // nearest geometry, then the last drawn. Deterministic: two hits can never
    // tie on all three keys (drawIndex is unique).
    //   1. layer rank DESC      — the layer painted last wins (top of the stack)
    //   2. stroke before AREA   — inside a pour is a weaker claim than on a line
    //   3. distance ASC         — within one layer, the nearest geometry wins
    //   4. draw order DESC      — then the last drawn, exactly as before
    std::sort(hits.begin(), hits.end(), [](const PickHit& a, const PickHit& b) {
        if (a.layerRank != b.layerRank)
            return a.layerRank > b.layerRank;
        if (a.contained != b.contained)
            return !a.contained;
        if (a.distance != b.distance)
            return a.distance < b.distance;
        return a.drawIndex > b.drawIndex;
    });
    return hits;
}

EntityId pickTopmost(const Document& doc, const Vec2d& point, double tolerance)
{
    const std::vector<PickHit> hits = pickStack(doc, point, tolerance);
    return hits.empty() ? kInvalidEntityId : hits.front().id;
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
