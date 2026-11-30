#include "Ratsnest.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>

#include <QColor>
#include <QCryptographicHash>
#include <QJsonArray>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"

namespace viki {
namespace pcb {
namespace {

// The board's quantum: one 1/10 000 mil unit (2.54e-5 mm). Two copper objects are
// joined when their shapes are within this distance — the same resolution the
// DRC uses to decide whether a measurement can disagree with a rule at all.
constexpr double kTol = 2.54e-5;

// Six decimals = one nanometre. Everything that enters a key or the digest is
// formatted at this precision, so the same board always hashes the same way.
QString fmt(double v) { return QString::number(v, 'f', 6); }

QString fmtPoint(const Vec2d& p) { return fmt(p.x) + QLatin1Char(',') + fmt(p.y); }

bool isCopperLayer(int layer) { return layer >= 1 && layer <= 32; }

struct Seg {
    Vec2d a, b;
};

double pointSegment(const Vec2d& p, const Vec2d& a, const Vec2d& b)
{
    const double vx = b.x - a.x, vy = b.y - a.y;
    const double len2 = vx * vx + vy * vy;
    if (len2 <= kTol * kTol)
        return std::hypot(p.x - a.x, p.y - a.y);
    double t = ((p.x - a.x) * vx + (p.y - a.y) * vy) / len2;
    t = std::max(0.0, std::min(1.0, t));
    return std::hypot(p.x - (a.x + t * vx), p.y - (a.y + t * vy));
}

double segmentDistance(const Vec2d& a, const Vec2d& b, const Vec2d& c, const Vec2d& d)
{
    const auto cross = [](const Vec2d& o, const Vec2d& p, const Vec2d& q) {
        return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x);
    };
    const double d1 = cross(c, d, a), d2 = cross(c, d, b);
    const double d3 = cross(a, b, c), d4 = cross(a, b, d);
    const bool cross_ = ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
    if (cross_)
        return 0.0;
    return std::min({pointSegment(a, c, d), pointSegment(b, c, d), pointSegment(c, a, b),
                     pointSegment(d, a, b)});
}

// Closest point on segment [a,b] to p.
Vec2d closestOnSegment(const Vec2d& p, const Vec2d& a, const Vec2d& b)
{
    const double vx = b.x - a.x, vy = b.y - a.y;
    const double len2 = vx * vx + vy * vy;
    if (len2 <= kTol * kTol)
        return a;
    double t = ((p.x - a.x) * vx + (p.y - a.y) * vy) / len2;
    t = std::max(0.0, std::min(1.0, t));
    return Vec2d{a.x + t * vx, a.y + t * vy};
}

// Ray casting. The polygon is the vertex ring (first point NOT repeated).
bool pointInPolygon(const Vec2d& p, const std::vector<Vec2d>& ring)
{
    if (ring.size() < 3)
        return false;
    bool inside = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Vec2d& pi = ring[i];
        const Vec2d& pj = ring[j];
        if (((pi.y > p.y) != (pj.y > p.y))
            && (p.x < (pj.x - pi.x) * (p.y - pi.y) / (pj.y - pi.y) + pi.x))
            inside = !inside;
    }
    return inside;
}

// One copper object, reduced to what "electrically touching" needs.
//
//   disk   — a circle: a via or a round pad, radius = its copper radius
//   filled — a CLOSED stroke of width 0: a pad outline, a fill or a pour; its
//            copper is the whole interior, not just the ring
//   stroke — an open polyline with a width: a track or an arc
struct Item {
    EntityId id = kInvalidEntityId;
    QString role;
    QString net;
    QString label;
    bool disk = false;
    bool filled = false;
    Vec2d center;               // disk only
    double radius = 0.0;        // disk: copper radius; stroke: half its width
    std::vector<Vec2d> pts;     // disk: {center}; else the vertex ring / polyline
    std::vector<Seg> segs;      // core segments (empty for a disk)
    // The ANCHOR is where a ratsnest edge lands on this object: the centre of a
    // pad, a via or a fill (a draughtsman connects terminals, and a CAM tool
    // draws pad-to-pad edges centre to centre), the nearest point of a track's
    // spine, the nearest point of a pour's outline. `hasAnchor` is what says so.
    bool hasAnchor = false;
    Vec2d anchor;
    int rawLayer = 0;
    QString viaLayers;
    std::vector<int> layers;    // Altium layer codes the copper occupies
    QString key;                // canonical ordering key — never the entity id
};

QString padRef(const Entity& e)
{
    const QString comp = e.extra().value(QStringLiteral("pcb.comp")).toString();
    const QString pad = e.extra().value(QStringLiteral("pcb.pad")).toString();
    if (comp.isEmpty() && pad.isEmpty())
        return QString();
    return comp + QLatin1Char('.') + pad;
}

QString labelOf(const QString& role, const Entity& e)
{
    if (role == QLatin1String("pad")) {
        const QString ref = padRef(e);
        return ref.isEmpty() ? QStringLiteral("pad") : QStringLiteral("pad ") + ref;
    }
    return role;
}

void buildKey(Item& it)
{
    QString k = it.role + QLatin1Char('|') + it.label;
    if (it.disk)
        k += QLatin1Char('|') + fmtPoint(it.center) + QLatin1Char('|') + fmt(it.radius);
    else
        for (const Vec2d& p : it.pts)
            k += QLatin1Char('|') + fmtPoint(p);
    it.key = k;
}

std::vector<Seg> segmentsOf(const std::vector<Vec2d>& pts, bool closed)
{
    std::vector<Seg> segs;
    for (size_t i = 0; i + 1 < pts.size(); ++i)
        segs.push_back({pts[i], pts[i + 1]});
    if (closed && pts.size() > 2)
        segs.push_back({pts.back(), pts.front()});
    return segs;
}

// ---------------------------------------------------------------- collection

struct Collected {
    std::vector<Item> items;
    std::vector<int> boardLayers;
    int multiLayerPads = 0;
    QStringList warnings;
};

Collected collect(const Document& doc)
{
    Collected c;
    std::set<int> copperLayers;

    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (role.isEmpty())
            continue;
        // Not conductors: board text, and a pour's holes (which belong to the
        // region that carries them — see the file comment in the header).
        if (role == QLatin1String("designator") || role == QLatin1String("comment")
            || role == QLatin1String("text") || role == QLatin1String("region_hole"))
            continue;
        if (role != QLatin1String("pad") && role != QLatin1String("track")
            && role != QLatin1String("arc") && role != QLatin1String("via")
            && role != QLatin1String("fill") && role != QLatin1String("region"))
            continue;
        const QString net = x.value(QStringLiteral("pcb.net")).toString();
        if (net.isEmpty())
            continue; // the file's "no net": it carries no connection to draw

        Item it;
        it.id = id;
        it.role = role;
        it.net = net;
        it.label = labelOf(role, *e);
        it.rawLayer = x.value(QStringLiteral("pcb.layer")).toInt(0);
        it.viaLayers = x.value(QStringLiteral("pcb.via_layers")).toString();

        if (const auto* circ = dynamic_cast<const CircleEntity*>(e)) {
            it.disk = true;
            it.center = circ->center();
            it.radius = circ->radius();
            it.pts.push_back(it.center);
        } else if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
            const bool closed = p->isClosed();
            for (const PolyVertex& v : p->vertices())
                it.pts.push_back(v.pos);
            if (it.pts.size() < 2)
                continue;
            it.filled = closed && p->width() <= 0.0;
            if (!it.filled)
                it.radius = p->width() / 2.0;
            it.segs = segmentsOf(it.pts, closed);
            if (it.segs.empty())
                continue;
        } else {
            continue; // not a shape this model knows how to measure
        }
        // The anchor: a pad / via / fill is a TERMINAL, and its ratsnest edge lands
        // on its centre (bounding-box centre: exact for a rectangle, a circle and
        // a stadium, and never dependent on how the outline was flattened). A
        // track and a pour have no terminal, so their edge lands on the nearest
        // point of their spine / outline.
        if (!it.disk
            && (it.role == QLatin1String("pad") || it.role == QLatin1String("fill")
                || it.role == QLatin1String("via"))) {
            double x0 = it.pts.front().x, x1 = x0, y0 = it.pts.front().y, y1 = y0;
            for (const Vec2d& p : it.pts) {
                x0 = std::min(x0, p.x);
                x1 = std::max(x1, p.x);
                y0 = std::min(y0, p.y);
                y1 = std::max(y1, p.y);
            }
            it.hasAnchor = true;
            it.anchor = Vec2d{(x0 + x1) / 2.0, (y0 + y1) / 2.0};
        } else if (it.disk) {
            it.hasAnchor = true;
            it.anchor = it.center;
        }
        buildKey(it);
        c.items.push_back(std::move(it));
        if (it.rawLayer == 74)
            c.multiLayerPads += 1;
    }

    // The copper layers this board actually uses: what a multi-layer pad and a
    // through via span. Same rule as the DRC's layerSetFor.
    for (const Item& it : c.items)
        if (isCopperLayer(it.rawLayer))
            copperLayers.insert(it.rawLayer);
    if (copperLayers.empty())
        copperLayers.insert(1);
    c.boardLayers.assign(copperLayers.begin(), copperLayers.end());

    // Expand every object onto the layers its copper really occupies.
    std::vector<Item> kept;
    kept.reserve(c.items.size());
    for (Item& it : c.items) {
        it.layers.clear();
        if (it.role == QLatin1String("via")) {
            int lo = 1, hi = 32;
            const QStringList parts = it.viaLayers.split(QLatin1Char('-'));
            bool ok = parts.size() == 2;
            if (ok) {
                lo = parts.at(0).toInt(&ok);
                int hiTmp = ok ? parts.at(1).toInt(&ok) : 0;
                if (ok) {
                    hi = hiTmp;
                    if (lo > hi)
                        std::swap(lo, hi);
                }
            }
            if (!ok) {
                lo = 1;
                hi = 32;
            }
            for (const int l : c.boardLayers)
                if (l >= lo && l <= hi)
                    it.layers.push_back(l);
            if (it.layers.empty())
                it.layers = c.boardLayers; // a barrel with no code: treat as through
        } else if (it.rawLayer == 74) {
            it.layers = c.boardLayers;
        } else if (isCopperLayer(it.rawLayer)) {
            it.layers = {it.rawLayer};
        }
        if (it.layers.empty()) {
            c.warnings.append(QStringLiteral("%1 on layer %2 is not on a copper layer — "
                                             "not counted")
                                  .arg(it.label)
                                  .arg(it.rawLayer));
            continue;
        }
        kept.push_back(std::move(it));
    }
    c.items = std::move(kept);
    // Canonical order: what every later step (and the digest) depends on. Sorted
    // by role/label/coordinates, NEVER by entity id, so rebuilding the same board
    // in another order cannot change the answer.
    std::sort(c.items.begin(), c.items.end(),
              [](const Item& a, const Item& b) { return a.key < b.key; });
    return c;
}

// ---------------------------------------------------------------- geometry

bool shareLayer(const Item& a, const Item& b)
{
    for (const int la : a.layers)
        for (const int lb : b.layers)
            if (la == lb)
                return true;
    return false;
}

int commonLayer(const Item& a, const Item& b)
{
    for (const int la : a.layers)
        for (const int lb : b.layers)
            if (la == lb)
                return la;
    return 0;
}

// Boundary-to-boundary distance of the two copper shapes (negative = overlapping).
double copperGap(const Item& a, const Item& b)
{
    double best = std::numeric_limits<double>::max();
    if (a.disk && b.disk) {
        best = (b.center - a.center).length() - a.radius - b.radius;
        return best;
    }
    const auto diskToPoly = [&](const Item& disk, const Item& poly) {
        double d = std::numeric_limits<double>::max();
        for (const Seg& s : poly.segs)
            d = std::min(d, pointSegment(disk.center, s.a, s.b));
        return std::max(0.0, d - disk.radius - poly.radius);
    };
    if (a.disk)
        return diskToPoly(a, b);
    if (b.disk)
        return diskToPoly(b, a);
    for (const Seg& sa : a.segs)
        for (const Seg& sb : b.segs) {
            best = std::min(best, segmentDistance(sa.a, sa.b, sb.a, sb.b));
            if (best <= 0.0)
                return -a.radius - b.radius;
        }
    return std::max(0.0, best - a.radius - b.radius);
}

// True when some point of `other`'s copper lies INSIDE the filled polygon `poly`
// — a track ending inside a pad, a pad sitting in a pour. Without this a
// boundary-only distance would call them disconnected.
bool coreInside(const Item& other, const Item& poly)
{
    if (!poly.filled)
        return false;
    if (other.disk)
        return pointInPolygon(other.center, poly.pts);
    for (const Vec2d& p : other.pts)
        if (pointInPolygon(p, poly.pts))
            return true;
    // A stroke that crosses the polygon is already caught by the boundary
    // distance; a stroke STRICTLY inside has all its vertices inside.
    return false;
}

bool touches(const Item& a, const Item& b)
{
    if (copperGap(a, b) <= kTol)
        return true;
    return coreInside(a, b) || coreInside(b, a);
}

// The two closest points of the two copper CENTRE-LINES — what the canvas paints
// the edge between. A disk's centre-line is its centre (so pad-to-pad edges run
// centre to centre, as a CAM tool draws them), a track's is its spine.
struct Closest {
    Vec2d a, b;
    double d = 0.0;
};

Closest closestPair(const Item& A, const Item& B)
{
    Closest best;
    // A terminal (pad / via / fill) contributes its CENTRE: pad-to-pad edges run
    // centre to centre, as Altium draws them, and the length reported is the
    // distance the canvas paints.
    if (A.hasAnchor && B.hasAnchor) {
        best.a = A.anchor;
        best.b = B.anchor;
        best.d = (B.anchor - A.anchor).length();
        return best;
    }
    if (A.hasAnchor) {
        best.a = A.anchor;
        best.d = std::numeric_limits<double>::max();
        for (const Seg& s : B.segs) {
            const Vec2d p = closestOnSegment(A.anchor, s.a, s.b);
            const double d = (p - A.anchor).length();
            if (d < best.d) {
                best.d = d;
                best.b = p;
            }
        }
        if (B.segs.empty()) { // a shape with no segment: its centre
            best.b = B.center;
            best.d = (B.center - A.anchor).length();
        }
        return best;
    }
    if (B.hasAnchor) {
        const Closest c = closestPair(B, A);
        best.a = c.b;
        best.b = c.a;
        best.d = c.d;
        return best;
    }
    if (A.disk && B.disk) {
        best.a = A.center;
        best.b = B.center;
        best.d = (B.center - A.center).length();
        return best;
    }
    if (A.disk) {
        best.a = A.center;
        best.d = std::numeric_limits<double>::max();
        for (const Seg& s : B.segs) {
            const Vec2d p = closestOnSegment(A.center, s.a, s.b);
            const double d = (p - A.center).length();
            if (d < best.d) {
                best.d = d;
                best.b = p;
            }
        }
        return best;
    }
    if (B.disk) {
        Closest c = closestPair(B, A);
        best.a = c.b;
        best.b = c.a;
        best.d = c.d;
        return best;
    }
    best.d = std::numeric_limits<double>::max();
    for (const Seg& sa : A.segs) {
        for (const Seg& sb : B.segs) {
            const double d = segmentDistance(sa.a, sa.b, sb.a, sb.b);
            if (d >= best.d)
                continue;
            // The witness pair: project each segment's ends onto the other.
            Vec2d pa = sa.a, pb = sb.a;
            double bd = std::numeric_limits<double>::max();
            // Ends-to-segment are enough for a witness that lies on both spines.
            const auto consider = [&](const Vec2d& onA, const Vec2d& onB, double dd) {
                if (dd < bd) {
                    bd = dd;
                    pa = onA;
                    pb = onB;
                }
            };
            consider(sa.a, closestOnSegment(sa.a, sb.a, sb.b),
                     pointSegment(sa.a, sb.a, sb.b));
            consider(sa.b, closestOnSegment(sa.b, sb.a, sb.b),
                     pointSegment(sa.b, sb.a, sb.b));
            consider(closestOnSegment(sb.a, sa.a, sa.b), sb.a,
                     pointSegment(sb.a, sa.a, sa.b));
            consider(closestOnSegment(sb.b, sa.a, sa.b), sb.b,
                     pointSegment(sb.b, sa.a, sa.b));
            best.d = d;
            best.a = pa;
            best.b = pb;
        }
    }
    return best;
}

// ---------------------------------------------------------------- union-find

class Dsu {
public:
    explicit Dsu(size_t n) : m_p(n) { std::iota(m_p.begin(), m_p.end(), 0); }
    int find(int x)
    {
        while (m_p[size_t(x)] != x) {
            m_p[size_t(x)] = m_p[size_t(m_p[size_t(x)])];
            x = m_p[size_t(x)];
        }
        return x;
    }
    bool unite(int a, int b)
    {
        a = find(a);
        b = find(b);
        if (a == b)
            return false;
        // The SMALLEST index wins, so the root of a group is its canonically
        // first member whatever the union order was.
        if (a > b)
            std::swap(a, b);
        m_p[size_t(b)] = a;
        return true;
    }

private:
    std::vector<int> m_p;
};

} // namespace

// ---------------------------------------------------------------- the report

RatsnestReport computeRatsnest(const Document& doc, const QString& netFilter)
{
    RatsnestReport rep;
    const Collected col = collect(doc);
    rep.multiLayerPads = col.multiLayerPads;
    rep.objects = int(col.items.size());

    // Group by net name (a map: the report is sorted by name, always).
    std::map<QString, std::vector<int>> byNet;
    for (size_t i = 0; i < col.items.size(); ++i) {
        const Item& it = col.items[i];
        if (!netFilter.isEmpty() && it.net != netFilter)
            continue;
        byNet[it.net].push_back(int(i));
    }

    QStringList digestLines;
    bool sawPour = false;

    for (auto& kv : byNet) {
        const QString& net = kv.first;
        const std::vector<int>& ids = kv.second;
        RatsnestNet netOut;
        netOut.name = net;
        netOut.objects = int(ids.size());
        rep.nets += 1;

        // 1. What already touches: union-find over the net's own copper.
        Dsu dsu(ids.size());
        // A pad (or a track) counts as "connected through a pour" only when a
        // pour is the ONE thing joining it: that is the declared approximation
        // and it is counted, not hidden.
        std::vector<char> nonPourNeighbour(ids.size(), 0);
        bool hasPour = false;
        for (size_t i = 0; i < ids.size(); ++i) {
            const Item& a = col.items[size_t(ids[i])];
            if (a.role == QLatin1String("region"))
                hasPour = true;
            for (size_t j = i + 1; j < ids.size(); ++j) {
                const Item& b = col.items[size_t(ids[j])];
                if (!shareLayer(a, b))
                    continue;
                if (!touches(a, b))
                    continue;
                dsu.unite(int(i), int(j));
                if (a.role != QLatin1String("region") && b.role != QLatin1String("region")) {
                    nonPourNeighbour[i] = 1;
                    nonPourNeighbour[j] = 1;
                }
            }
        }
        if (hasPour)
            sawPour = true;

        // 2. Islands, in canonical (index) order.
        std::map<int, std::vector<int>> groups;
        for (size_t i = 0; i < ids.size(); ++i)
            groups[dsu.find(int(i))].push_back(int(i));
        netOut.groups = int(groups.size());
        rep.groups += netOut.groups;

        if (hasPour) {
            std::map<int, bool> groupHasPour;
            for (auto& g : groups)
                for (const int i : g.second)
                    if (col.items[size_t(ids[size_t(i)])].role == QLatin1String("region"))
                        groupHasPour[g.first] = true;
            for (size_t i = 0; i < ids.size(); ++i) {
                if (col.items[size_t(ids[i])].role != QLatin1String("pad"))
                    continue;
                const int root = dsu.find(int(i));
                if (groupHasPour.count(root) && !nonPourNeighbour[i])
                    rep.padsThroughPour += 1;
            }
        }

        // 3. One edge per pair of islands to join: the minimum spanning tree over
        //    the islands, measured centre-line to centre-line.
        std::vector<std::vector<int>> islandList;
        islandList.reserve(groups.size());
        for (auto& g : groups)
            islandList.push_back(g.second);

        if (islandList.size() > 1) {
            struct Cand {
                double d = 0.0;
                int gi = 0, gj = 0;
                int itemI = 0, itemJ = 0;
                Vec2d a, b;
                int layer = 0;
            };
            std::vector<Cand> cands;
            for (size_t gi = 0; gi < islandList.size(); ++gi) {
                for (size_t gj = gi + 1; gj < islandList.size(); ++gj) {
                    Cand best;
                    bool have = false;
                    for (const int ii : islandList[gi]) {
                        const Item& A = col.items[size_t(ids[size_t(ii)])];
                        for (const int jj : islandList[gj]) {
                            const Item& B = col.items[size_t(ids[size_t(jj)])];
                            // NO layer filter here: two islands of the same net
                            // that share no copper layer MUST still be joined by
                            // an edge — that is exactly the missing via. The
                            // common layer is reported (0 = through) but it is
                            // not a condition.
                            const Closest c = closestPair(A, B);
                            if (!have || c.d < best.d - 1e-12) {
                                best.d = c.d;
                                best.gi = int(gi);
                                best.gj = int(gj);
                                best.itemI = ii;
                                best.itemJ = jj;
                                best.a = c.a;
                                best.b = c.b;
                                best.layer = commonLayer(A, B);
                                have = true;
                            }
                        }
                    }
                    if (have)
                        cands.push_back(best);
                }
            }
            std::sort(cands.begin(), cands.end(), [](const Cand& x, const Cand& y) {
                if (x.d != y.d)
                    return x.d < y.d;
                if (x.gi != y.gi)
                    return x.gi < y.gi;
                return x.gj < y.gj;
            });

            Dsu mst(islandList.size());
            for (const Cand& c : cands) {
                if (!mst.unite(c.gi, c.gj))
                    continue;
                const Item& A = col.items[size_t(ids[size_t(c.itemI)])];
                const Item& B = col.items[size_t(ids[size_t(c.itemJ)])];
                RatsnestEdge e;
                e.net = net;
                e.a = RatsnestAnchor{c.a, A.id, A.label, A.role, A.rawLayer};
                e.b = RatsnestAnchor{c.b, B.id, B.label, B.role, B.rawLayer};
                e.length = c.d;
                e.layer = c.layer;
                // The anchor's layer: the object's own code for a track, the via's
                // start layer, and "multi" for a pad spanning everything.
                netOut.edgesDetail.push_back(e);
                if (islandList.size() > 0
                    && int(netOut.edgesDetail.size()) == int(islandList.size()) - 1)
                    break;
            }
            netOut.edges = int(netOut.edgesDetail.size());
        }

        if (netOut.edges > 0)
            rep.incompleteNets += 1;
        rep.edges += netOut.edges;

        for (const RatsnestEdge& e : netOut.edgesDetail) {
            digestLines << QStringLiteral("%1|%2|%3|%4|%5|%6")
                               .arg(e.net, e.a.label, fmtPoint(e.a.pos), e.b.label,
                                    fmtPoint(e.b.pos), fmt(e.length));
        }

        rep.netsDetail.push_back(std::move(netOut));
    }

    // A filtered net that carries no copper still has to be ANSWERED, not
    // silently omitted: "NET X: no copper" is information.
    if (!netFilter.isEmpty() && rep.netsDetail.empty()) {
        RatsnestNet empty;
        empty.name = netFilter;
        rep.netsDetail.push_back(empty);
    }

    if (sawPour)
        rep.warnings
            << QStringLiteral("a pour is its outline area: its holes are drawn as "
                              "separate rings but a thermal spoke is part of the "
                              "pour's own geometry, so the holes are not honoured as "
                              "exclusions (%1 pad(s) touch their net through a pour "
                              "only)")
                   .arg(rep.padsThroughPour);
    rep.warnings << col.warnings; // objects the model could not place on copper

    // The digest covers the edges and nothing else: not the ids, not the order the
    // objects were created in.
    std::sort(digestLines.begin(), digestLines.end());
    const QByteArray joinedText = digestLines.join(QLatin1Char('\n')).toUtf8();
    rep.digest = QStringLiteral("sha256:")
                 + QString::fromLatin1(
                     QCryptographicHash::hash(joinedText, QCryptographicHash::Sha256).toHex());
    return rep;
}

QString ratsnestToText(const RatsnestReport& r, const QString& source,
                       const QString& netFilter)
{
    QStringList out;
    out << QStringLiteral("PCB ratsnest — %1").arg(source);
    out << QStringLiteral("%1 net(s) · %2 incomplete · %3 island(s) · %4 edge(s) · "
                          "%5 copper object(s) · %6 multi-layer pad(s)")
               .arg(r.nets)
               .arg(r.incompleteNets)
               .arg(r.groups)
               .arg(r.edges)
               .arg(r.objects)
               .arg(r.multiLayerPads);
    out << QStringLiteral("digest %1").arg(r.digest);
    for (const RatsnestNet& n : r.netsDetail) {
        if (n.objects == 0) {
            out << QStringLiteral("NET %1 — no copper on this board").arg(n.name);
            continue;
        }
        out << QStringLiteral("NET %1  %2  objects=%3 islands=%4 edges=%5%6")
                   .arg(n.name,
                        QStringLiteral("colour #%1")
                            .arg(ratsnestColor(n.name), 6, 16, QLatin1Char('0')))
                   .arg(n.objects)
                   .arg(n.groups)
                   .arg(n.edges)
                   .arg(n.edges == 0 ? QStringLiteral("  (complete)") : QString());
        for (const RatsnestEdge& e : n.edgesDetail)
            out << QStringLiteral("  %1 (%2) -> %3 (%4)  %5 mm  layer %6")
                       .arg(e.a.label, fmtPoint(e.a.pos), e.b.label, fmtPoint(e.b.pos),
                            fmt(e.length))
                       .arg(e.layer);
    }
    if (r.edges == 0)
        out << QStringLiteral("the board is fully routed on this model: every net is "
                              "one island");
    if (!netFilter.isEmpty() && r.edges == 0)
        out << QStringLiteral("filter: NET %1").arg(netFilter);
    for (const QString& w : r.warnings)
        out << QStringLiteral("warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

QJsonObject ratsnestToJson(const RatsnestReport& r, const QString& netFilter)
{
    QJsonObject root;
    root.insert(QStringLiteral("units"), QStringLiteral("mm"));
    if (!netFilter.isEmpty())
        root.insert(QStringLiteral("filter"), netFilter);
    QJsonObject stats;
    stats.insert(QStringLiteral("nets"), r.nets);
    stats.insert(QStringLiteral("incomplete_nets"), r.incompleteNets);
    stats.insert(QStringLiteral("islands"), r.groups);
    stats.insert(QStringLiteral("edges"), r.edges);
    stats.insert(QStringLiteral("objects"), r.objects);
    stats.insert(QStringLiteral("multilayer_pads"), r.multiLayerPads);
    stats.insert(QStringLiteral("pads_through_pour"), r.padsThroughPour);
    stats.insert(QStringLiteral("digest"), r.digest);
    root.insert(QStringLiteral("stats"), stats);
    QJsonArray nets;
    for (const RatsnestNet& n : r.netsDetail) {
        QJsonObject o;
        o.insert(QStringLiteral("name"), n.name);
        // The colour the canvas paints this net's edges with, so a headless proof
        // can look for it in a capture instead of trusting a description.
        o.insert(QStringLiteral("colour"),
                 QStringLiteral("#%1").arg(ratsnestColor(n.name), 6, 16, QLatin1Char('0')));
        o.insert(QStringLiteral("objects"), n.objects);
        o.insert(QStringLiteral("islands"), n.groups);
        o.insert(QStringLiteral("edges"), n.edges);
        QJsonArray edges;
        for (const RatsnestEdge& e : n.edgesDetail) {
            QJsonObject eo;
            eo.insert(QStringLiteral("length"), e.length);
            eo.insert(QStringLiteral("layer"), e.layer);
            for (int side = 0; side < 2; ++side) {
                const RatsnestAnchor& a = side == 0 ? e.a : e.b;
                QJsonObject ao;
                ao.insert(QStringLiteral("label"), a.label);
                ao.insert(QStringLiteral("role"), a.role);
                ao.insert(QStringLiteral("entity"), double(a.id));
                ao.insert(QStringLiteral("layer"), a.layer);
                eo.insert(side == 0 ? QStringLiteral("a") : QStringLiteral("b"), ao);
            }
            edges.append(eo);
        }
        o.insert(QStringLiteral("edge_list"), edges);
        nets.append(o);
    }
    root.insert(QStringLiteral("nets"), nets);
    QJsonArray warnings;
    for (const QString& w : r.warnings)
        warnings.append(w);
    root.insert(QStringLiteral("warnings"), warnings);
    return root;
}

uint32_t ratsnestColor(const QString& net)
{
    // FNV-1a over the UTF-8 name: qHash() is seed-randomised per process and would
    // give a net a different colour in every session.
    uint32_t h = 2166136261u;
    for (const char ch : net.toUtf8()) {
        h ^= uint32_t(uchar(ch));
        h *= 16777619u;
    }
    const int hue = int(h % 360u);
    return QColor::fromHsl(hue, 235, 165).rgb() & 0xFFFFFFu;
}

} // namespace pcb
} // namespace viki
