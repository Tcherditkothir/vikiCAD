#include "Ratsnest.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <set>

#include <QColor>
#include <QCryptographicHash>
#include <QElapsedTimer>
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

Collected collect(const Document& doc, const std::vector<RatsnestMove>& moves = {})
{
    Collected c;
    std::set<int> copperLayers;

    const auto findMove = [&moves](EntityId id) -> const RatsnestMove* {
        for (const RatsnestMove& m : moves)
            if (m.id == id)
                return &m;
        return nullptr;
    };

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

        bool closedRing = false;
        if (const auto* circ = dynamic_cast<const CircleEntity*>(e)) {
            it.disk = true;
            it.center = circ->center();
            it.radius = circ->radius();
            it.pts.push_back(it.center);
        } else if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
            closedRing = p->isClosed();
            for (const PolyVertex& v : p->vertices())
                it.pts.push_back(v.pos);
            if (it.pts.size() < 2)
                continue;
            it.filled = closedRing && p->width() <= 0.0;
            if (!it.filled)
                it.radius = p->width() / 2.0;
            it.segs = segmentsOf(it.pts, closedRing);
            if (it.segs.empty())
                continue;
        } else {
            continue; // not a shape this model knows how to measure
        }

        // PCB-UX1 — the PENDING PLACEMENT, applied here and nowhere else: the
        // object's copper is moved exactly as the preview shows it, so every
        // later step (touching, anchors, edges) is computed on the geometry the
        // hand is about to write. The document is never touched.
        if (!moves.empty()) {
            if (const RatsnestMove* mv = findMove(id)) {
                if (!mv->polyline.empty()) {
                    it.pts = mv->polyline;
                    it.segs = segmentsOf(it.pts, closedRing);
                    if (it.segs.empty())
                        continue;
                } else {
                    for (Vec2d& p : it.pts)
                        p = Vec2d{p.x + mv->delta.x, p.y + mv->delta.y};
                    if (it.disk)
                        it.center = it.pts.front();
                    // The SEGMENTS are the copper `touches` and `closestPair` measure:
                    // shifting the vertices without rebuilding them would leave the
                    // preview's pad at its OLD place while the edge landed at the new
                    // one — measured 2026-12-01: a pad dragged 10 mm off its track
                    // still answered "connected" in the preview and "1 edge" once
                    // written. One geometry, one reconstruction.
                    it.segs = segmentsOf(it.pts, closedRing);
                }
            }
        }
        // The anchor: a pad / via / fill is a TERMINAL, and its ratsnest edge lands
        // on its centre (bounding-box centre: exact for a rectangle, a circle and
        // a stadium, and never dependent on how the outline was flattened). A
        // track and a pour have no terminal, so its edge lands on the nearest
        // point of its spine / outline.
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

namespace {

// PCB-UX1 — ONE NET'S ANSWER, and enough to decide whether it must be redone.
//
// The connectivity of a net depends on that net's own copper and on nothing
// else (two different nets are never joined — A1's contract, proven by a test).
// So a net is the unit of caching, and its validity is a hash of the geometry it
// was computed from: an entity moved, added or removed inside the net changes
// the hash; a net nobody touched keeps its answer.
struct NetResult {
    RatsnestNet net;
    QStringList digestLines;
    int padsThroughPour = 0;
    bool sawPour = false;
    quint64 signature = 0;
};

// What a recompute has to notice, and nothing else: every field that enters
// `touches`, `closestPair` or the report. The entity id is deliberately NOT in
// it — a rebuilt document renumbers ids, and that is not a change of copper.
quint64 signatureOf(const std::vector<const Item*>& items)
{
    quint64 h = 1469598103934665603ULL; // FNV-1a, 64 bit
    const auto mix = [&h](const void* data, size_t bytes) {
        const auto* p = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < bytes; ++i) {
            h ^= p[i];
            h *= 1099511628211ULL;
        }
    };
    for (const Item* it : items) {
        const QByteArray key = it->key.toUtf8();
        mix(key.constData(), size_t(key.size()));
        const QByteArray via = it->viaLayers.toUtf8();
        mix(via.constData(), size_t(via.size()));
        mix(&it->radius, sizeof(double));
        mix(&it->rawLayer, sizeof(int));
        for (const int l : it->layers)
            mix(&l, sizeof(int));
        const unsigned char flags = static_cast<unsigned char>((it->disk ? 1 : 0) | (it->filled ? 2 : 0));
        mix(&flags, 1);
        const unsigned char end = 0;
        mix(&end, 1); // a separator: "ab"+"c" must not hash like "a"+"bc"
    }
    return h;
}

NetResult computeNet(const QString& net, const std::vector<const Item*>& items)
{
    NetResult res;
    RatsnestNet& netOut = res.net;
    netOut.name = net;
    netOut.objects = int(items.size());
    res.signature = signatureOf(items);

    // 1. What already touches: union-find over the net's own copper.
    Dsu dsu(items.size());
    // A pad (or a track) counts as "connected through a pour" only when a
    // pour is the ONE thing joining it: that is the declared approximation
    // and it is counted, not hidden.
    std::vector<char> nonPourNeighbour(items.size(), 0);
    bool hasPour = false;
    for (size_t i = 0; i < items.size(); ++i) {
        const Item& a = *items[i];
        if (a.role == QLatin1String("region"))
            hasPour = true;
        for (size_t j = i + 1; j < items.size(); ++j) {
            const Item& b = *items[j];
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
    res.sawPour = hasPour;

    // 2. Islands, in canonical (index) order.
    std::map<int, std::vector<int>> groups;
    for (size_t i = 0; i < items.size(); ++i)
        groups[dsu.find(int(i))].push_back(int(i));
    netOut.groups = int(groups.size());

    if (hasPour) {
        std::map<int, bool> groupHasPour;
        for (auto& g : groups)
            for (const int i : g.second)
                if (items[size_t(i)]->role == QLatin1String("region"))
                    groupHasPour[g.first] = true;
        for (size_t i = 0; i < items.size(); ++i) {
            if (items[i]->role != QLatin1String("pad"))
                continue;
            const int root = dsu.find(int(i));
            if (groupHasPour.count(root) && !nonPourNeighbour[i])
                res.padsThroughPour += 1;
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
                    const Item& A = *items[size_t(ii)];
                    for (const int jj : islandList[gj]) {
                        const Item& B = *items[size_t(jj)];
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
            const Item& A = *items[size_t(c.itemI)];
            const Item& B = *items[size_t(c.itemJ)];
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

    for (const RatsnestEdge& e : netOut.edgesDetail) {
        res.digestLines << QStringLiteral("%1|%2|%3|%4|%5|%6")
                               .arg(e.net, e.a.label, fmtPoint(e.a.pos), e.b.label,
                                    fmtPoint(e.b.pos), fmt(e.length));
    }
    return res;
}

// The report from per-net answers: the counters are sums, the digest is the same
// sha256 over the same sorted lines, so an incremental answer and a full one are
// indistinguishable to every caller.
RatsnestReport assembleReport(const std::map<QString, NetResult>& nets,
                              const QString& netFilter, int objects, int multiLayerPads,
                              const QStringList& collectWarnings)
{
    RatsnestReport rep;
    rep.objects = objects;
    rep.multiLayerPads = multiLayerPads;

    QStringList digestLines;
    bool sawPour = false;
    for (const auto& kv : nets) {
        const NetResult& nr = kv.second;
        rep.nets += 1;
        rep.groups += nr.net.groups;
        rep.edges += nr.net.edges;
        if (nr.net.edges > 0)
            rep.incompleteNets += 1;
        rep.padsThroughPour += nr.padsThroughPour;
        sawPour = sawPour || nr.sawPour;
        digestLines << nr.digestLines;
        rep.netsDetail.push_back(nr.net);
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
    rep.warnings << collectWarnings; // objects the model could not place on copper

    // The digest covers the edges and nothing else: not the ids, not the order the
    // objects were created in.
    std::sort(digestLines.begin(), digestLines.end());
    const QByteArray joinedText = digestLines.join(QLatin1Char('\n')).toUtf8();
    rep.digest = QStringLiteral("sha256:")
                 + QString::fromLatin1(
                     QCryptographicHash::hash(joinedText, QCryptographicHash::Sha256).toHex());
    return rep;
}

// Groups the collected copper by net, in the report's (name) order.
std::map<QString, std::vector<const Item*>> groupByNet(const Collected& col,
                                                       const QString& netFilter)
{
    std::map<QString, std::vector<const Item*>> byNet;
    for (const Item& it : col.items) {
        if (!netFilter.isEmpty() && it.net != netFilter)
            continue;
        byNet[it.net].push_back(&it);
    }
    return byNet;
}

} // namespace

RatsnestReport computeRatsnest(const Document& doc, const QString& netFilter,
                               const std::vector<RatsnestMove>& moves)
{
    const Collected col = collect(doc, moves);
    const std::map<QString, std::vector<const Item*>> byNet = groupByNet(col, netFilter);
    std::map<QString, NetResult> nets;
    for (const auto& kv : byNet)
        nets.emplace(kv.first, computeNet(kv.first, kv.second));
    return assembleReport(nets, netFilter, int(col.items.size()), col.multiLayerPads,
                          col.warnings);
}

// ---------------------------------------------------------------- the live cache

struct RatsnestCache::Impl {
    std::map<QString, NetResult> nets;      // by net name, the report's order
    std::map<QString, quint64> signatures;  // the geometry each answer came from
};

RatsnestCache::RatsnestCache() : m_impl(new Impl) {}
RatsnestCache::~RatsnestCache() = default;

bool RatsnestCache::update(const Document& doc)
{
    QElapsedTimer timer;
    timer.start();

    const Collected col = collect(doc);
    lastCollectMicros = timer.nsecsElapsed() / 1000;
    const std::map<QString, std::vector<const Item*>> byNet = groupByNet(col, QString());

    std::map<QString, NetResult> next;
    std::map<QString, quint64> nextSignatures;
    int recomputed = 0;
    for (const auto& kv : byNet) {
        const quint64 signature = signatureOf(kv.second);
        const auto oldSignature = m_impl->signatures.find(kv.first);
        auto oldNet = m_impl->nets.find(kv.first);
        if (oldSignature != m_impl->signatures.end() && oldNet != m_impl->nets.end()
            && oldSignature->second == signature) {
            next.emplace(kv.first, std::move(oldNet->second));
        } else {
            next.emplace(kv.first, computeNet(kv.first, kv.second));
            ++recomputed;
        }
        nextSignatures.emplace(kv.first, signature);
    }
    // A net that lost all its copper is a change too, even though nothing had to
    // be computed: the report must stop carrying it.
    const bool vanished = m_built && m_impl->nets.size() != next.size();

    m_impl->nets = std::move(next);
    m_impl->signatures = std::move(nextSignatures);
    const bool first = !m_built;
    m_report = assembleReport(m_impl->nets, QString(), int(col.items.size()),
                              col.multiLayerPads, col.warnings);
    m_built = true;

    lastUpdateMicros = timer.nsecsElapsed() / 1000;
    lastNetsRecomputed = recomputed;
    lastNetsTotal = int(m_impl->nets.size());
    lastObjects = int(col.items.size());
    lastRescan = first;
    return first || recomputed > 0 || vanished;
}

RatsnestReport RatsnestCache::preview(const Document& doc,
                                      const std::vector<RatsnestMove>& moves)
{
    QElapsedTimer timer;
    timer.start();

    const Collected col = collect(doc, moves);
    lastCollectMicros = timer.nsecsElapsed() / 1000;
    const std::map<QString, std::vector<const Item*>> byNet = groupByNet(col, QString());

    // The preview is assembled into a LOCAL map: an answer about geometry that
    // does not exist yet must never become the cache's answer.
    std::map<QString, NetResult> shown;
    int recomputed = 0;
    for (const auto& kv : byNet) {
        const quint64 signature = signatureOf(kv.second);
        const auto cachedSignature = m_impl->signatures.find(kv.first);
        const auto cachedNet = m_impl->nets.find(kv.first);
        if (cachedSignature != m_impl->signatures.end() && cachedNet != m_impl->nets.end()
            && cachedSignature->second == signature) {
            shown.emplace(kv.first, cachedNet->second); // untouched net: reuse as-is
        } else {
            shown.emplace(kv.first, computeNet(kv.first, kv.second));
            ++recomputed;
        }
    }
    RatsnestReport shownReport = assembleReport(shown, QString(), int(col.items.size()),
                                                 col.multiLayerPads, col.warnings);

    lastUpdateMicros = timer.nsecsElapsed() / 1000;
    lastNetsRecomputed = recomputed;
    lastNetsTotal = int(shown.size());
    lastObjects = int(col.items.size());
    lastRescan = false;
    return shownReport;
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
