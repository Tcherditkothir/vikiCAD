#include "HitTest.h"

#include <algorithm>

#include "geom/GeomUtil.h"

// E2 — the pick PRIORITY is the renderer's own order made explicit.
//
// A click on a board lands on whatever is drawn ON TOP at that pixel: the silk
// before the top copper, the top copper before the bottom copper. That is not a
// new convention: it is the order the canvas already paints in (Layer::rank,
// lower paints first — CanvasWidget::paintDocument, doc/GerberRole.h). "What you
// see is what you pick" is the rule.
//
// The full order, applied in this sequence:
//   1. layer rank DESC      — the layer painted last wins (top of the stack)
//   2. PAD before anything  — a pad is the terminal a draughtsman clicks, and a
//                             net-less track or a pour ring crosses its centre
//                             (measured on S5M0PCBA1, E5's "click a pad to light
//                             its net": the pad centre picked a net-less track)
//   3. stroke before AREA   — a line drawn exactly here beats "inside this pour":
//                             with a ground pour covering most of a layer,
//                             containment would otherwise take every click away
//                             from the tracks on it
//   4. distance ASC         — within one layer, the nearest geometry wins
//   5. draw order DESC      — then the last drawn, exactly as before
//
// On a document whose layers all share the default rank (any 2D sketch) rule 1
// is inert and the answer is the nearest entity, as it always was. `pick()`
// keeps that historical nearest-first contract (TRIM/ERASE targets, the schematic
// canvas); `pickTopmost()` is the CLICK rule and is what the board uses.
//
// A pad, fill or region is a solid AREA and is hit from its interior, not only
// from its rim (measured on S5M0PCBA1: the middle of a 1.5 mm pad selected
// nothing, the rim being 0.75 mm away at a 0.69 mm tolerance).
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

// Is `p` INSIDE one of the entity's closed contours? This is the "area" half of
// the priority order: an object you are inside makes a weaker claim than a line
// you are on, so the two are ranked separately.
bool insideAnyRing(const PrimitiveList& list, const Vec2d& p)
{
    for (const StrokePrimitive& s : list.strokes) {
        const size_t n = s.points.size();
        if (n < 3)
            continue;
        const Vec2d d0 = s.points.front() - s.points.back();
        const bool ring = s.closed || d0.lengthSq() <= 1e-18;
        if (ring && insideClosedPolygon(s.points, p))
            return true;
    }
    return false;
}

// How `e` claims the point: the distance to its nearest stroke (0 inside solid
// board copper) and whether the point is merely INSIDE it.
struct HitMeasure {
    double distance = std::numeric_limits<double>::max();
    bool contained = false;
};

HitMeasure measureHit(const Document& doc, const Entity& e, const Vec2d& p, double tolerance)
{
    const PrimitiveList list = flatten(doc, e, tolerance * 0.1);
    HitMeasure m;
    const bool solid = solidCopper(e);
    m.contained = solid && insideAnyRing(list, p);
    m.distance = distanceToPrimitives(list, p, solid);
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

std::vector<PickHit> pickStack(const Document& doc, const Vec2d& point, double tolerance)
{
    // The stack is a BOARD fact. A sheet also has ranked layers (wires above
    // symbols) but no physical stack, and ranking by them would make a wire 1.3 mm
    // away beat the pin under the cursor — measured on S5M0PCBA1.SchDoc, where
    // E5's "click a symbol" gesture stopped selecting the symbol. Off a board the
    // ranks are forced equal and the order falls back to distance, i.e. the
    // nearest-first answer this program has always given.
    const bool board = doc.hasPcbTags();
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
        const Layer* layer = board ? doc.layer(e->layerId()) : nullptr;
        hits.push_back(PickHit{id, layer ? layer->rank : 0, m.distance, index, m.contained,
                               board && isPad(*e)});
    }
    // Deterministic: two hits can never tie on every key (drawIndex is unique).
    std::sort(hits.begin(), hits.end(), [](const PickHit& a, const PickHit& b) {
        if (a.layerRank != b.layerRank)
            return a.layerRank > b.layerRank;
        if (a.isPad != b.isPad)
            return a.isPad;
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
