#include "pcb/ActiveRoute.h"

#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/Drc.h"
#include "pcb/Polygon.h"
#include "pcb/Ratsnest.h"

// PCB-B6 (M8) — see pcb/ActiveRoute.h for the contract. This file is the
// geometry (lane offsets, fan-in/fan-out), the measurement (probe before write)
// and the bookkeeping (what each lane cost, whether it connects).
namespace viki {
namespace pcb {
namespace {

constexpr double kTol = 1e-6; // mm
// The DRC's own tolerance on a probe margin (pcb/Route.cpp carries the same).
constexpr double kDrcEps = kDrcToleranceMm; // the DRC's own tolerance (pcb/Drc.h)
// The sharpest guide turn an offset accepts at a vertex. Below this cosine the
// mitre is longer than 5x the offset asked — the lane would spike past the
// neighbouring lane, and refusing by name is more honest than drawing it.
constexpr double kMinMiterCos = 0.2;
constexpr double kDegree = 180.0 / 3.14159265358979323846;
// A node whose two directions differ by more than this is a CORNER, not a
// collinear joint — the same 1° pcb/Gloss.h measures with.
constexpr double kCornerCos = 0.99985; // cos(1°)

struct Guide {
    std::vector<Vec2d> pts;  // duplicates removed
    std::vector<Vec2d> dir;  // unit, one per segment
    std::vector<Vec2d> nrm;  // left normal, one per segment
    double length = 0.0;
};

bool makeGuide(const std::vector<Vec2d>& raw, Guide& g, QString& why)
{
    g = Guide{};
    for (const Vec2d& p : raw) {
        if (g.pts.empty() || (p - g.pts.back()).length() > kTol)
            g.pts.push_back(p);
    }
    if (g.pts.size() < 2) {
        why = QStringLiteral("the guide needs at least two distinct points");
        return false;
    }
    const int n = int(g.pts.size());
    g.dir.resize(size_t(n - 1));
    g.nrm.resize(size_t(n - 1));
    for (int i = 0; i + 1 < n; ++i) {
        const Vec2d d = g.pts[size_t(i) + 1] - g.pts[size_t(i)];
        const double len = d.length();
        g.dir[size_t(i)] = d / len;
        g.nrm[size_t(i)] = g.dir[size_t(i)].perp();
        g.length += len;
    }
    return true;
}

// The number of interior vertices where the polyline BENDS. Duplicates are
// dropped first so a padded request does not invent corners.
int cornerCount(const std::vector<Vec2d>& raw)
{
    std::vector<Vec2d> pts;
    for (const Vec2d& p : raw) {
        if (pts.empty() || (p - pts.back()).length() > kTol)
            pts.push_back(p);
    }
    int corners = 0;
    for (size_t k = 1; k + 1 < pts.size(); ++k) {
        const Vec2d d0 = pts[k] - pts[k - 1];
        const Vec2d d1 = pts[k + 1] - pts[k];
        const double l0 = d0.length(), l1 = d1.length();
        if (l0 <= kTol || l1 <= kTol)
            continue;
        if (d0.dot(d1) / (l0 * l1) < kCornerCos)
            ++corners;
    }
    return corners;
}

// One lane's copper as the document holds it, restricted to `ids` when given
// (the gloss deletes segments, so the ids a lane was written with are not the
// ids it ends up with).
struct CopperMeasure {
    int tracks = 0;
    int corners = 0;
    double length = 0.0;
};

CopperMeasure measureCopper(const Document& doc, const QString& net, int layer,
                            const std::vector<EntityId>* only)
{
    struct Seg {
        Vec2d a, b;
    };
    std::vector<Seg> segs;
    CopperMeasure m;
    for (const EntityId id : doc.drawOrder()) {
        if (only != nullptr
            && std::find(only->begin(), only->end(), id) == only->end())
            continue;
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track")
            && x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("arc"))
            continue;
        if (!net.isEmpty() && x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        if (x.value(QStringLiteral("pcb.layer")).toInt(0) != layer)
            continue;
        const auto* p = dynamic_cast<const PolylineEntity*>(e);
        if (!p)
            continue;
        const auto& v = p->vertices();
        for (size_t i = 0; i + 1 < v.size(); ++i) {
            if ((v[i + 1].pos - v[i].pos).length() <= kTol)
                continue;
            segs.push_back(Seg{v[i].pos, v[i + 1].pos});
            m.length += (v[i + 1].pos - v[i].pos).length();
        }
        ++m.tracks;
    }
    // A corner is a node where exactly two of these segments meet and they bend.
    // Quantised to the file's own 1/10 000 mil quantum so two endpoints that the
    // importer rounded land on the same key.
    std::vector<std::pair<QString, std::vector<Vec2d>>> nodes;
    const auto addDir = [&nodes](const Vec2d& at, const Vec2d& dir) {
        const QString k = QStringLiteral("%1:%2")
                              .arg(std::llround(at.x * 1e4))
                              .arg(std::llround(at.y * 1e4));
        for (auto& n : nodes) {
            if (n.first == k) {
                n.second.push_back(dir);
                return;
            }
        }
        nodes.push_back({k, {dir}});
    };
    for (const Seg& s : segs) {
        addDir(s.a, s.b - s.a);
        addDir(s.b, s.a - s.b);
    }
    for (const auto& n : nodes) {
        if (n.second.size() != 2)
            continue;
        const Vec2d d0 = n.second[0], d1 = n.second[1];
        // Stored one pointing INTO the node, one OUT of it: compare the through
        // direction, i.e. the negation of the incoming one.
        const double c = Vec2d{-d0.x, -d0.y}.dot(d1) / (d0.length() * d1.length());
        if (c < kCornerCos)
            ++m.corners;
    }
    return m;
}

// Every net already declared a differential pair by the board's design model.
QSet<QString> diffPairNets(const NetClassSet& classes)
{
    QSet<QString> out;
    for (const NetClass& c : classes.classes) {
        if (c.kind != ClassKind::DifferentialPair || c.superClass)
            continue;
        if (c.members.size() < 2)
            continue;
        for (const QString& m : c.members)
            out.insert(m);
    }
    return out;
}

struct Lane {
    ActiveRouteNet info;
    std::vector<Vec2d> pts; // the full route polyline
    double lateral = 0.0;   // where its start anchor falls on the guide's normal
    // PCB-M8v — THE LANE'S STACK. `toLayer` 0 = the historic gesture (one layer,
    // no via). Otherwise the copper before `viaIndex` is on the bundle's layer,
    // after it on `toLayer`, and ONE barrel sits on the node `viaIndex`.
    int toLayer = 0;
    int changeAt = -1;  // 0-based guide vertex the change was asked at
    Vec2d viaPoint;     // where the barrel goes, on THIS lane's own offset
    int viaIndex = -1;  // index of viaPoint in `pts`
    ViaStyle via;       // resolved from the board's RoutingVias rule, never typed

    bool changesLayer() const { return toLayer > 0; }
};

// The stack that applies to one lane: an exact (net, connection) match beats a
// net-wide one, which beats the bundle-wide one; between two equally specific
// clauses the LAST given wins, because that is how a caller overrides.
const LaneStack* stackFor(const std::vector<LaneStack>& stacks, const QString& net, int connection)
{
    const LaneStack* best = nullptr;
    int bestScore = -1;
    for (const LaneStack& s : stacks) {
        if (!s.net.isEmpty() && s.net != net)
            continue;
        if (s.connection != 0 && s.connection != connection)
            continue;
        const int score = (s.net.isEmpty() ? 0 : 2) + (s.connection == 0 ? 0 : 1);
        if (score >= bestScore) {
            bestScore = score;
            best = &s;
        }
    }
    return best;
}

// A polyline with its arc-length parameterisation — what a lane's spine is
// before it is cut down to the stretch the connection actually needs.
struct Arc {
    std::vector<Vec2d> pts;
    std::vector<double> s; // cumulative length at each point
    double length = 0.0;
};

Arc makeArc(const std::vector<Vec2d>& pts)
{
    Arc a;
    a.pts = pts;
    a.s.assign(pts.size(), 0.0);
    for (size_t i = 1; i < pts.size(); ++i) {
        a.s[i] = a.s[i - 1] + (pts[i] - pts[i - 1]).length();
        a.length = a.s[i];
    }
    return a;
}

// The point at distance `s` along an arc, clamped to its ends.
Vec2d pointAt(const Arc& a, double s)
{
    if (a.pts.empty())
        return Vec2d{0.0, 0.0};
    if (s <= 0.0 || a.pts.size() == 1)
        return a.pts.front();
    if (s >= a.length)
        return a.pts.back();
    for (size_t i = 1; i < a.pts.size(); ++i) {
        if (a.s[i] < s)
            continue;
        const double len = a.s[i] - a.s[i - 1];
        if (len <= kTol)
            return a.pts[i];
        return a.pts[i - 1] + (a.pts[i] - a.pts[i - 1]) * ((s - a.s[i - 1]) / len);
    }
    return a.pts.back();
}

// The distance along the arc of the point closest to `p`.
double projectOnArc(const Arc& a, const Vec2d& p)
{
    double best = 0.0;
    double bestD = std::numeric_limits<double>::max();
    for (size_t i = 1; i < a.pts.size(); ++i) {
        const Vec2d u = a.pts[i] - a.pts[i - 1];
        const double len = u.length();
        if (len <= kTol)
            continue;
        double t = (p - a.pts[i - 1]).dot(u) / (len * len);
        t = std::max(0.0, std::min(1.0, t));
        const Vec2d q = a.pts[i - 1] + u * t;
        const double d = (p - q).length();
        if (d < bestD) {
            bestD = d;
            best = a.s[i - 1] + t * len;
        }
    }
    if (a.pts.size() == 1)
        return 0.0;
    return best;
}

// The stretch of an arc between two distances, endpoints interpolated, vertices
// strictly inside kept. This is what makes a CHAIN sane: the lane that joins
// island k to island k+1 runs along the corridor between them, instead of
// running the whole corridor out and back.
void trimArc(const Arc& a, double s0, double s1, std::vector<Vec2d>& out)
{
    out.clear();
    if (s1 < s0)
        std::swap(s0, s1);
    out.push_back(pointAt(a, s0));
    for (size_t i = 0; i < a.pts.size(); ++i) {
        if (a.s[i] > s0 + kTol && a.s[i] < s1 - kTol)
            out.push_back(a.pts[i]);
    }
    out.push_back(pointAt(a, s1));
}

} // namespace

// ------------------------------------------------------------------ geometry

bool offsetGuide(const std::vector<Vec2d>& guide, double d, std::vector<Vec2d>& out,
                 QString& why)
{
    out.clear();
    why.clear();
    Guide g;
    if (!makeGuide(guide, g, why))
        return false;
    const size_t n = g.pts.size();
    out.resize(n);
    out[0] = g.pts[0] + g.nrm[0] * d;
    out[n - 1] = g.pts[n - 1] + g.nrm[n - 2] * d;
    for (size_t k = 1; k + 1 < n; ++k) {
        const Vec2d m = g.nrm[k - 1] + g.nrm[k];
        if (m.length() <= 1e-9) {
            why = QStringLiteral("the guide reverses at point %1 — a lane cannot be offset "
                                 "past a 180° turn")
                      .arg(k + 1);
            return false;
        }
        const Vec2d mu = m / m.length();
        const double c = mu.dot(g.nrm[k]);
        if (c < kMinMiterCos) {
            const double turn =
                std::acos(std::max(-1.0, std::min(1.0, g.dir[k - 1].dot(g.dir[k])))) * kDegree;
            why = QStringLiteral("the guide turns %1° at point %2 — too sharp for a lane offset "
                                 "of %3 mm")
                      .arg(turn, 0, 'f', 1)
                      .arg(k + 1)
                      .arg(std::fabs(d), 0, 'f', 4);
            return false;
        }
        out[k] = g.pts[k] + mu * (d / c);
    }
    return true;
}

// --------------------------------------------------------------- the bundle

namespace {

// PCB-POURS-D — is this blocking set NOTHING BUT pours that can be carved? The
// MEASURE pass asks it before the write pass is allowed to touch the board, so a
// hop (or a barrel) that crosses the fill is counted as a CARVE and not as a
// refusal — and a set that mixes a pour with a track or a pad stays a refusal,
// named exactly as before. `why` carries the first object that is not one.
bool allCarveablePours(const Document& doc, const std::vector<BlockingCopper>& blockers,
                       QString& why)
{
    bool any = false;
    for (const BlockingCopper& bc : blockers) {
        if (bc.margin >= -kDrcEps)
            break; // sorted by margin: past the first one that fits, nothing blocks
        any = true;
        const bool pour =
            bc.role == QLatin1String("region") || bc.role == QLatin1String("region_hole");
        if (!pour || !pourCanBeCarved(doc, bc.id, &why))
            return false;
    }
    return any;
}

} // namespace

ActiveRouteReport activeRoute(Document& doc, const ActiveRouteOptions& options,
                              const NetClassSet& classes, const RuleLibrary& rules,
                              const ClearanceMatrix& matrix)
{
    ActiveRouteReport rep;
    rep.mode = options.mode;
    rep.layer = options.layer;
    rep.netsRequested = int(options.nets.size());

    if (options.nets.empty()) {
        rep.error = QStringLiteral("a bundle is at least one net");
        return rep;
    }
    if (options.layer < 1 || options.layer > 32) {
        rep.error = QStringLiteral("layer %1 is not a copper layer (1..32) — a track lives on "
                                   "one copper layer, and a via is not this gesture")
                        .arg(options.layer);
        return rep;
    }
    Guide guide;
    QString why;
    if (!makeGuide(options.guide, guide, why)) {
        rep.error = why;
        return rep;
    }
    rep.guideLength = guide.length;

    const QSet<QString> pairs = diffPairNets(classes);

    // ------------------------------------------------- what the board holds now
    QStringList nets;
    for (const QString& n : options.nets) {
        if (n.trimmed().isEmpty() || nets.contains(n))
            continue;
        nets << n;
        rep.before.nets += 1;
    }
    if (nets.isEmpty()) {
        rep.error = QStringLiteral("a bundle is at least one named net");
        return rep;
    }

    // PCB-M8v — the copper layers this gesture may touch: the bundle's own, plus
    // every layer a stack names. `before`/`after` are then measured on the same
    // set, so a lane that dives is counted where it actually went.
    std::vector<int> copperLayers{options.layer};
    for (const LaneStack& s : options.stacks) {
        if (s.to >= 1 && s.to <= 32
            && std::find(copperLayers.begin(), copperLayers.end(), s.to) == copperLayers.end())
            copperLayers.push_back(s.to);
    }

    const auto stats = [&doc, &copperLayers](const QStringList& names) {
        BundleStats s;
        s.nets = int(names.size());
        for (const QString& n : names) {
            for (const int layer : copperLayers) {
                const CopperMeasure m = measureCopper(doc, n, layer, nullptr);
                s.tracks += m.tracks;
                s.corners += m.corners;
                s.length += m.length;
            }
        }
        return s;
    };
    rep.before = stats(nets);

    // ------------------------------------------------------------- the anchors
    // ONE LANE PER CONNECTION. The ratsnest (A1) already names every connection a
    // net still misses — N islands, N-1 edges, each with its two anchors — so the
    // planner takes exactly that list instead of insisting on a single edge. A
    // net's lanes are its CHAIN: oriented from the anchor that falls leftmost on
    // the guide's first normal, then ordered by that same coordinate.
    std::vector<Lane> lanes;
    const Vec2d g0 = guide.pts.front();
    const Vec2d n0 = guide.nrm.front();

    for (const QString& net : nets) {
        if (pairs.contains(net)) {
            const QString detail = QStringLiteral("declared a differential pair by the board — this "
                                                  "gesture would route one half of a pair as an "
                                                  "independent lane, and that is refused");
            ++rep.netsRefused;
            rep.messages << QStringLiteral("NET %1: %2").arg(net, detail);
            continue;
        }
        const RatsnestReport rn = computeRatsnest(doc, net);
        const RatsnestNet* nn = nullptr;
        for (const RatsnestNet& candidate : rn.netsDetail) {
            if (candidate.name == net)
                nn = &candidate;
        }
        if (!nn || nn->objects == 0) {
            ++rep.netsRefused;
            rep.messages << QStringLiteral("NET %1: no copper on this board under that name").arg(net);
            continue;
        }
        if (nn->edges == 0) {
            ++rep.netsSkipped;
            rep.messages << QStringLiteral("NET %1: already complete — the ratsnest misses nothing, "
                                           "so there is nothing to route")
                                .arg(net);
            continue;
        }
        if (int(nn->edgesDetail.size()) != nn->edges || nn->groups != nn->edges + 1) {
            ++rep.netsRefused;
            rep.messages << QStringLiteral("NET %1: the ratsnest reports %2 connection(s) over %3 "
                                           "island(s) but details %4 of them — the chain cannot be "
                                           "built from a report that does not add up")
                                .arg(net)
                                .arg(nn->edges)
                                .arg(nn->groups)
                                .arg(nn->edgesDetail.size());
            continue;
        }

        const RouteStyle style = resolveRouteStyle(doc, classes, rules, net, options.layer);
        if (!style.widthFound) {
            ++rep.netsRefused;
            rep.messages << QStringLiteral("NET %1: no Width rule resolved for this net on layer %2 — "
                                           "a lane with no width is not a lane")
                                .arg(net)
                                .arg(options.layer);
            continue;
        }

        for (const RatsnestEdge& e : nn->edgesDetail) {
            Lane lane;
            lane.info.name = net;
            lane.info.connections = nn->edges;
            lane.info.islands = nn->groups;
            // THE LANE ENTERS THE CORRIDOR AT ITS NEAR END: it runs from the
            // anchor that comes first along the guide's direction, exactly as it
            // did when a net had one lane. Its PLACE across the corridor — the
            // lateral — is then read off that start anchor, and that is what
            // orders the bundle (and a net's own chain) left to right.
            const double sa = (e.a.pos - g0).dot(guide.dir.front());
            const double sb = (e.b.pos - g0).dot(guide.dir.front());
            const double la = (e.a.pos - g0).dot(n0);
            const double lb = (e.b.pos - g0).dot(n0);
            bool aFirst = sa < sb;
            if (sa == sb)
                aFirst = la < lb || (la == lb && e.a.label < e.b.label);
            lane.info.start = aFirst ? e.a.pos : e.b.pos;
            lane.info.end = aFirst ? e.b.pos : e.a.pos;
            lane.info.startOn = aFirst ? e.a.label : e.b.label;
            lane.info.endOn = aFirst ? e.b.label : e.a.label;

            lane.info.widthFound = style.widthFound;
            lane.info.width = style.width;
            lane.info.widthParam = style.widthParam;
            lane.info.widthRule = style.widthRule;
            lane.info.widthRuleSet = style.widthRuleSet;
            lane.lateral = aFirst ? la : lb;
            lanes.push_back(std::move(lane));
        }
    }

    // A net that cannot be planned abandons the bundle BEFORE anything is
    // measured or written: a bundle is the set, not a subset.
    // Every way out of this function publishes the lanes it planned, so a
    // refusal can be read lane by lane instead of only as a total.
    const auto publishLanes = [&rep, &lanes]() {
        rep.laneDetail.clear();
        rep.laneDetail.reserve(lanes.size());
        for (const Lane& lane : lanes)
            rep.laneDetail.push_back(lane.info);
    };
    // ------------------------------------------------- the stacks, before planning
    // A clause that cannot be honoured is named BEFORE anything is measured, and
    // the whole bundle is abandoned: a bundle whose lanes have no stack to keep is
    // not the bundle that was asked for.
    for (const LaneStack& s : options.stacks) {
        if (s.to == 0)
            continue;
        if (s.to < 1 || s.to > 32) {
            rep.error = QStringLiteral("the stack of NET %1 names layer %2, which is not a copper "
                                       "layer (1..32) — nothing was measured and nothing was "
                                       "written")
                            .arg(s.net.isEmpty() ? QStringLiteral("*") : s.net)
                            .arg(s.to);
            publishLanes();
            return rep;
        }
        if (s.to == options.layer) {
            rep.error = QStringLiteral("the stack of NET %1 changes from layer %2 to layer %2 — a "
                                       "via joins two DIFFERENT layers, so nothing was written")
                            .arg(s.net.isEmpty() ? QStringLiteral("*") : s.net)
                            .arg(s.to);
            publishLanes();
            return rep;
        }
        if (s.changeAt < 0 || s.changeAt >= int(guide.pts.size())) {
            rep.error = QStringLiteral("the stack of NET %1 changes layer at guide point %2, but the "
                                       "guide has %3 point(s) — nothing was measured and nothing "
                                       "was written")
                            .arg(s.net.isEmpty() ? QStringLiteral("*") : s.net)
                            .arg(s.changeAt + 1)
                            .arg(guide.pts.size());
            publishLanes();
            return rep;
        }
        if (!s.net.isEmpty() && !nets.contains(s.net)) {
            rep.error = QStringLiteral("the stack names NET %1, which is not in the bundle — a stack "
                                       "no lane of this gesture can wear is a typo, not a "
                                       "request").arg(s.net);
            publishLanes();
            return rep;
        }
    }

    if (rep.netsRefused > 0) {
        rep.error = QStringLiteral("%1 net(s) of the bundle cannot be planned — nothing was "
                                   "measured and nothing was written")
                        .arg(rep.netsRefused);
        publishLanes();
        return rep;
    }
    if (lanes.size() < 2) {
        rep.error = QStringLiteral("fewer than two connections would actually be routed (%1 net(s) "
                                   "skipped as already complete) — a bundle needs two lanes")
                        .arg(rep.netsSkipped);
        publishLanes();
        return rep;
    }
    rep.connections = int(lanes.size());

    // ------------------------------------------------------------- lane order
    // Left to right on the guide's first normal. That is what keeps the fan-in
    // and the fan-out from crossing each other, and it is what orders a net's own
    // lanes into the chain island k -> island k+1.
    std::stable_sort(lanes.begin(), lanes.end(), [](const Lane& x, const Lane& y) {
        if (x.lateral != y.lateral)
            return x.lateral < y.lateral;
        if (x.info.name != y.info.name)
            return x.info.name < y.info.name;
        return x.info.startOn < y.info.startOn;
    });
    // The connection index is this lane's place in its own net's chain, so the
    // report and every refusal can say "connection 2 of 5 of NetPIC24F_17". The
    // lane NUMBER is fixed here too: a refusal raised before the plan loop (the
    // via size a board forbids, issue #16) has to name its lane, not print "-1".
    QHash<QString, int> ranked;
    for (size_t i = 0; i < lanes.size(); ++i) {
        lanes[i].info.connection = ++ranked[lanes[i].info.name];
        lanes[i].info.lane = int(i);
    }

    // ------------------------------------------------------------- the stacks
    // PCB-M8v — WHICH LANE CHANGES LAYER, resolved now that a lane knows its place
    // in its net's chain (a lane is named by (net, connection)). The barrel's SIZE
    // is the board's own RoutingVias rule through `resolveRouteStyle` — never a
    // constant — so a lane that asks for a change on a board that states no via
    // size is refused by name and nothing is written.
    QHash<QString, RouteStyle> netStyles;
    for (const QString& net : nets)
        netStyles.insert(net, resolveRouteStyle(doc, classes, rules, net, options.layer));
    for (Lane& lane : lanes) {
        lane.info.layer = options.layer;
        const LaneStack* st = stackFor(options.stacks, lane.info.name, lane.info.connection);
        if (st == nullptr || st->to == 0)
            continue;
        const RouteStyle& style = netStyles[lane.info.name];
        // ISSUE #16 — THE SIZE LADDER, widest scope first: the lane's own instance
        // size (CHANGE … VIA), then the bundle-wide one, then the board's rule.
        // A caller who names nothing gets exactly the rule, as before.
        const double asked = st->viaDiameter > 0.0 ? st->viaDiameter : options.viaDiameter;
        const double dia = asked > 0.0 ? asked : style.via.diameter;
        if (!style.via.found || !(dia > 0.0)) {
            rep.error = QStringLiteral("NET %1, connection %2 of %3 changes layer at guide point %4, "
                                       "but the board states no via size (%5) — the layer change is "
                                       "refused and nothing was written")
                            .arg(lane.info.name)
                            .arg(lane.info.connection)
                            .arg(lane.info.connections)
                            .arg(st->changeAt + 1)
                            .arg(style.via.detail.isEmpty()
                                     ? QStringLiteral("no RoutingVias rule resolved")
                                     : style.via.detail);
            publishLanes();
            return rep;
        }
        // AN INSTANCE SIZE IS CHECKED AGAINST THE BOARD, not against a constant:
        // a barrel needs a wall around the rule's drill, and the rule states the
        // range of widths the board itself accepts (MINWIDTH / MAXWIDTH). A size
        // outside either is refused BY NAME, with the rule, the parameter and its
        // value, before anything is written — a number typed is not a licence.
        if (asked > 0.0) {
            QString why;
            if (style.via.hole > 0.0 && dia <= style.via.hole + kTol)
                why = QStringLiteral("it does not exceed the %1 rule's HOLEWIDTH (%2 mm), so the "
                                     "barrel would have no wall")
                          .arg(style.via.rule.isEmpty() ? QStringLiteral("RoutingVias")
                                                        : style.via.rule)
                          .arg(style.via.hole, 0, 'f', 4);
            else if (style.via.minWidth > 0.0 && dia < style.via.minWidth - kTol)
                why = QStringLiteral("it is below the %1 rule's MINWIDTH (%2 mm)")
                          .arg(style.via.rule.isEmpty() ? QStringLiteral("RoutingVias")
                                                        : style.via.rule)
                          .arg(style.via.minWidth, 0, 'f', 4);
            else if (style.via.maxWidth > 0.0 && dia > style.via.maxWidth + kTol)
                why = QStringLiteral("it is above the %1 rule's MAXWIDTH (%2 mm)")
                          .arg(style.via.rule.isEmpty() ? QStringLiteral("RoutingVias")
                                                        : style.via.rule)
                          .arg(style.via.maxWidth, 0, 'f', 4);
            if (!why.isEmpty()) {
                rep.error = QStringLiteral("NET %1, connection %2 of %3 asks for a %4 mm via at guide "
                                           "point %5, but %6 — the layer change is refused and "
                                           "nothing was written")
                                .arg(lane.info.name)
                                .arg(lane.info.connection)
                                .arg(lane.info.connections)
                                .arg(dia, 0, 'f', 4)
                                .arg(st->changeAt + 1)
                                .arg(why);
                publishLanes();
                return rep;
            }
        }
        lane.toLayer = st->to;
        lane.changeAt = st->changeAt;
        lane.via = style.via;
        lane.via.diameter = dia;
        lane.info.changeLayer = st->to;
        lane.info.changeAt = st->changeAt + 1; // 1-based in every message
        lane.info.viaDiameter = dia;
        lane.info.viaHole = style.via.hole;
        lane.info.viaRule = style.via.rule;
        lane.info.viaRuleSet = style.via.ruleSet;
        lane.info.viaSizeSource = asked > 0.0 ? QStringLiteral("CHANGE VIA")
                                             : QStringLiteral("the RoutingVias rule");
    }

    // ------------------------------------------------------------ the pitch
    // width_i/2 + gap + width_{i+1}/2, asked for, never guessed — BETWEEN TWO
    // DIFFERENT NETS. Two links of the SAME net are one copper, not two lanes:
    // they may share the corridor (a chain that turns a corner would otherwise be
    // pushed out of the very channel its own pads left free), so their pitch is
    // zero and the ratsnest merges them. The rule stays authoritative wherever it
    // has something to say, i.e. between neighbours that are not the same net.
    std::vector<double> pitch(lanes.size(), 0.0);
    // The copper a lane has AT a guide vertex: the layer(s) it sits on there, and
    // whether that copper is a BARREL. Before its change point a lane is on the
    // bundle's layer, after it on its new one, and AT the change point it carries
    // a barrel on both.
    const auto copperAt = [&options](const Lane& l, int k) {
        std::vector<std::pair<int, bool>> out;
        if (!l.changesLayer() || k != l.changeAt) {
            const int layer = (l.changesLayer() && k > l.changeAt) ? l.toLayer : options.layer;
            out.push_back({layer, false});
            return out;
        }
        out.push_back({options.layer, true});
        out.push_back({l.toLayer, true});
        return out;
    };
    for (size_t i = 0; i + 1 < lanes.size(); ++i) {
        if (lanes[i].info.name == lanes[i + 1].info.name) {
            lanes[i].info.gap = 0.0;
            lanes[i + 1].info.gap = 0.0;
            lanes[i].info.gapRule = QStringLiteral("same net — one copper");
            lanes[i + 1].info.gapRule = QStringLiteral("same net — one copper");
            continue;
        }
        const ClearanceRequirement req =
            requiredClearance(classes, rules, matrix, lanes[i].info.name, QStringLiteral("track"),
                              lanes[i + 1].info.name, QStringLiteral("track"), options.layer);
        if (!req.answered || req.conflict) {
            rep.error = QStringLiteral("the distance between lane %1 (%2, connection %3) and lane %4 "
                                       "(%5, connection %6) is not answered (%7) — a bundle whose "
                                       "lanes have no distance to keep is not a bundle")
                            .arg(i)
                            .arg(lanes[i].info.name)
                            .arg(lanes[i].info.connection)
                            .arg(i + 1)
                            .arg(lanes[i + 1].info.name)
                            .arg(lanes[i + 1].info.connection)
                            .arg(req.conflict ? QStringLiteral("two clearance-matrix entries tie")
                                              : QStringLiteral("no Clearance rule and no matrix "
                                                               "entry"));
            publishLanes();
            return rep;
        }
        lanes[i].info.gap = req.mm;
        lanes[i].info.gapRule = req.rule;
        lanes[i].info.gapRuleSet = req.ruleSet;
        lanes[i + 1].info.gap = req.mm;
        lanes[i + 1].info.gapRule = req.rule;
        lanes[i + 1].info.gapRuleSet = req.ruleSet;
        const double trackPitch = lanes[i].info.width / 2.0 + req.mm + options.extraGap
                                  + lanes[i + 1].info.width / 2.0;
        pitch[i] = trackPitch;
        // PCB-M8v — AND THE BARREL'S PITCH. Where a lane dives, the copper at that
        // vertex is a circle of the via's diameter, not a 0.2000 mm track: 0.7000
        // against 0.2000 is 3.5x wider, so a bundle spaced for its tracks alone is
        // illegal exactly at the vertex where it changes layer. Both change points
        // of the pair are measured, on every layer the two lanes share there, with
        // (via/via or via/track) asked of the SAME chain as the track pair.
        double need = 0.0;
        int needAt = 0;
        for (const int k : {lanes[i].changeAt, lanes[i + 1].changeAt}) {
            if (k < 0)
                continue;
            for (const auto& a : copperAt(lanes[i], k)) {
                for (const auto& b : copperAt(lanes[i + 1], k)) {
                    if (a.first != b.first)
                        continue;
                    if (!a.second && !b.second)
                        continue; // the track pair already asked, on this very layer
                    const ClearanceRequirement barrelReq = requiredClearance(
                        classes, rules, matrix, lanes[i].info.name,
                        a.second ? QStringLiteral("via") : QStringLiteral("track"),
                        lanes[i + 1].info.name,
                        b.second ? QStringLiteral("via") : QStringLiteral("track"), a.first);
                    if (!barrelReq.answered || barrelReq.conflict) {
                        rep.error = QStringLiteral("the distance between lane %1 (%2) and lane %3 "
                                                   "(%4) AT THE BARREL on guide point %5 / layer %6 "
                                                   "is not answered — a bundle that dives together "
                                                   "must know how far apart its vias keep")
                                        .arg(i)
                                        .arg(lanes[i].info.name)
                                        .arg(i + 1)
                                        .arg(lanes[i + 1].info.name)
                                        .arg(k + 1)
                                        .arg(a.first);
                        publishLanes();
                        return rep;
                    }
                    const double ri = a.second ? lanes[i].info.viaDiameter / 2.0
                                               : lanes[i].info.width / 2.0;
                    const double rj = b.second ? lanes[i + 1].info.viaDiameter / 2.0
                                               : lanes[i + 1].info.width / 2.0;
                    const double d = ri + barrelReq.mm + options.extraGap + rj;
                    if (d > need) {
                        need = d;
                        needAt = k + 1;
                    }
                }
            }
        }
        if (need > trackPitch + kTol) {
            pitch[i] = need;
            rep.messages << QStringLiteral("lane %1 / lane %2: the pitch is the BARREL's, not the "
                                           "track's — %3 mm apart at guide point %4 (%5 mm via "
                                           "diameter against %6 / %7 mm tracks)")
                                .arg(i)
                                .arg(i + 1)
                                .arg(need, 0, 'f', 4)
                                .arg(needAt)
                                .arg(std::max(lanes[i].info.viaDiameter, lanes[i + 1].info.viaDiameter),
                                     0, 'f', 4)
                                .arg(lanes[i].info.width, 0, 'f', 4)
                                .arg(lanes[i + 1].info.width, 0, 'f', 4);
        }
    }
    // A LANE IS SEEDED WHERE ITS CONNECTION ACTUALLY STARTS, then pushed out only
    // as far as the pitch demands. A centred packing would draw every tail across
    // its neighbour's pad — the corridor would be tidy and the fan-in wrong. So
    // lane i starts at the lateral position of its own start anchor and moves
    // right only when the lane before it is too close.
    std::vector<double> offset(lanes.size(), 0.0);
    for (size_t i = 0; i < lanes.size(); ++i) {
        offset[i] = lanes[i].lateral;
        if (i > 0 && offset[i] < offset[i - 1] + pitch[i - 1])
            offset[i] = offset[i - 1] + pitch[i - 1];
    }
    // PCB-M8v — the outer lanes are tracks for their whole run, but a lane that
    // dives is a BARREL at its change point, so the bundle's edge is taken on the
    // widest copper that lane actually puts down.
    const auto widest = [](const Lane& l) {
        return l.changesLayer() ? std::max(l.info.width, l.via.diameter) : l.info.width;
    };
    rep.bundleWidth = (offset.back() + widest(lanes.back()) / 2.0)
                      - (offset.front() - widest(lanes.front()) / 2.0);

    // ------------------------------------------------------------ the lanes
    for (size_t i = 0; i < lanes.size(); ++i) {
        Lane& lane = lanes[i];
        lane.info.lane = int(i);
        lane.info.offset = offset[i];
        std::vector<Vec2d> spine;
        if (!offsetGuide(guide.pts, offset[i], spine, why)) {
            rep.error = QStringLiteral("NET %1, connection %2 of %3: %4")
                            .arg(lane.info.name)
                            .arg(lane.info.connection)
                            .arg(lane.info.connections)
                            .arg(why);
            publishLanes();
            return rep;
        }
        lane.pts.push_back(lane.info.start);
        // The lane follows the STRETCH of corridor that lies between its two
        // anchors: that is what keeps a chain's middle links short instead of
        // running the whole river out and back over their own copper.
        const Arc arc = makeArc(spine);
        double s0 = projectOnArc(arc, lane.info.start);
        double s1 = projectOnArc(arc, lane.info.end);
        if (s1 < s0)
            std::swap(s0, s1);
        double sVia = -1.0;
        if (lane.changesLayer()) {
            sVia = arc.s[size_t(lane.changeAt)];
            // THE BARREL MUST LAND INSIDE THE STRETCH THIS LANE RUNS. At its very
            // end it would sit on a pad anchor, and outside it the lane never goes
            // there at all — both would be a via hanging off the lane's own copper.
            if (!(sVia > s0 + kTol && sVia < s1 - kTol)) {
                rep.error = QStringLiteral("NET %1, connection %2 of %3: the layer change at guide "
                                           "point %4 falls %5 mm along the corridor, outside the "
                                           "stretch this lane runs (%6 to %7 mm) — the via would "
                                           "hang off the lane's own copper, so nothing was written")
                                .arg(lane.info.name)
                                .arg(lane.info.connection)
                                .arg(lane.info.connections)
                                .arg(lane.changeAt + 1)
                                .arg(sVia, 0, 'f', 4)
                                .arg(s0, 0, 'f', 4)
                                .arg(s1, 0, 'f', 4);
                publishLanes();
                return rep;
            }
        }
        std::vector<Vec2d> stretch;
        if (lane.changesLayer()) {
            std::vector<Vec2d> head, tail;
            trimArc(arc, s0, sVia, head);
            trimArc(arc, sVia, s1, tail);
            stretch = std::move(head);
            for (const Vec2d& p : tail) {
                if ((p - stretch.back()).length() > kTol)
                    stretch.push_back(p);
            }
        } else {
            trimArc(arc, s0, s1, stretch);
        }
        for (const Vec2d& p : stretch) {
            if ((p - lane.pts.back()).length() > kTol)
                lane.pts.push_back(p);
        }
        if ((lane.info.end - lane.pts.back()).length() > kTol)
            lane.pts.push_back(lane.info.end);
        if (lane.changesLayer()) {
            lane.viaPoint = pointAt(arc, sVia);
            lane.info.viaAt = lane.viaPoint;
            for (size_t k = 0; k < lane.pts.size(); ++k) {
                if ((lane.pts[k] - lane.viaPoint).length() <= kTol) {
                    lane.viaIndex = int(k);
                    break;
                }
            }
            if (lane.viaIndex <= 0) {
                rep.error = QStringLiteral("NET %1, connection %2 of %3: the layer change at guide "
                                           "point %4 is not a node of the lane's own polyline — no "
                                           "via can be placed where there is no copper, so nothing "
                                           "was written")
                                .arg(lane.info.name)
                                .arg(lane.info.connection)
                                .arg(lane.info.connections)
                                .arg(lane.changeAt + 1);
                publishLanes();
                return rep;
            }
        }
        lane.info.corners = cornerCount(lane.pts);
    }

    // ------------------------------------------------------ MEASURE, then write
    // A DRY RUN over the whole bundle first: every hop of every lane is measured
    // against the board as it stands, so the report can say how much of the
    // corridor is free BEFORE anything is negotiated and written. In STOP a
    // blocked hop is fatal here — nothing is written at all, which is the card's
    // stop criterion. With a negotiating mode the measure pass is the baseline
    // the negotiation starts from, and the write pass is what may fail (the
    // caller then rolls the transaction back, so no half-bundle survives).
    QStringList refusals;
    for (const Lane& lane : lanes) {
        for (size_t k = 0; k + 1 < lane.pts.size(); ++k) {
            // PCB-M8v — the hop's layer: before the change the lane is on the
            // bundle's layer, after it on the new one. Measuring the second half on
            // the old layer would green-light a bottom-layer run against top-layer
            // copper and hand the DRC a violation this pass was supposed to catch.
            const int hopLayer = (lane.viaIndex >= 0 && int(k) >= lane.viaIndex) ? lane.toLayer
                                                                                : options.layer;
            const ClearanceProbe p =
                probeSegment(doc, lane.pts[k], lane.pts[k + 1], lane.info.width, lane.info.name,
                             hopLayer, classes, rules, matrix);
            ++rep.measuredHops;
            if (p.measured && p.margin < -kDrcEps) {
                // PCB-POURS-D — A POUR IS NOT A WALL: a hop whose only obstacles are
                // carveable pours is not a refusal, it is a hop the write pass carves
                // exactly as `placeSegment` does for a single track. It is still
                // measured HERE, before anything is written, so the bundle's own
                // promise ("the whole corridor is measured first") covers the carve.
                QString poursWhy;
                if (allCarveablePours(doc, blockingCopper(doc, lane.pts[k], lane.pts[k + 1],
                                                          lane.info.width, lane.info.name,
                                                          hopLayer, classes, rules, matrix),
                                      poursWhy)) {
                    ++rep.pourHops;
                } else {
                    ++rep.refusedHops;
                    if (refusals.size() < 12) {
                        refusals << QStringLiteral("NET %1, connection %2 of %3 (lane %4) hop %5: "
                                                   "%6 mm to net %7 (%8) on layer %9, %10 mm "
                                                   "required by the rules")
                                        .arg(lane.info.name)
                                        .arg(lane.info.connection)
                                        .arg(lane.info.connections)
                                        .arg(lane.info.lane)
                                        .arg(k + 1)
                                        .arg(p.distance, 0, 'f', 4)
                                        .arg(p.netB, p.pair)
                                        .arg(hopLayer)
                                        .arg(p.required, 0, 'f', 4);
                    }
                }
            }
        }
    }
    // The BARRELS, measured before anything is written on BOTH layers they join —
    // with the same `probeVia` the write pass will use, so the two cannot disagree.
    for (const Lane& lane : lanes) {
        if (!lane.changesLayer())
            continue;
        ++rep.measuredVias;
        bool blocked = false;
        // PCB-POURS-D — a barrel whose obstacles are only carveable pours is not a
        // refusal either: the fill it lands in is cut at the clearance the rules ask.
        bool poursOnly = true;
        QStringList viaRefusals;
        for (const int layer : {std::min(options.layer, lane.toLayer),
                                std::max(options.layer, lane.toLayer)}) {
            const ClearanceProbe p = probeVia(doc, lane.viaPoint, lane.info.viaDiameter,
                                              lane.info.name, layer, classes, rules, matrix);
            if (!(p.measured && p.margin < -kDrcEps))
                continue;
            blocked = true;
            QString why;
            if (poursOnly
                && !allCarveablePours(doc, blockingDisk(doc, lane.viaPoint, lane.info.viaDiameter,
                                                        lane.info.name, layer, classes, rules,
                                                        matrix),
                                      why))
                poursOnly = false;
            viaRefusals << QStringLiteral("NET %1, connection %2 of %3: the via of the lane does "
                                          "not fit at guide point %4 — %5 mm to net %6 (%7) on "
                                          "layer %8, %9 mm required by the rules")
                               .arg(lane.info.name)
                               .arg(lane.info.connection)
                               .arg(lane.info.connections)
                               .arg(lane.changeAt + 1)
                               .arg(p.distance, 0, 'f', 4)
                               .arg(p.netB, p.pair)
                               .arg(layer)
                               .arg(p.required, 0, 'f', 4);
        }
        if (!blocked)
            continue;
        if (poursOnly) {
            ++rep.pourVias;
            continue;
        }
        ++rep.refusedVias;
        for (const QString& line : viaRefusals)
            if (refusals.size() < 12)
                refusals << line;
    }
    if ((rep.refusedHops > 0 || rep.refusedVias > 0) && options.mode == ConflictMode::Stop) {
        const QString barrels =
            rep.refusedVias > 0
                ? QStringLiteral(" and %1 via(s) of %2").arg(rep.refusedVias).arg(rep.measuredVias)
                : QString();
        rep.error = QStringLiteral("the corridor is not clean: %1 hop(s) of %2 measured%3 would "
                                   "break clearance, and the mode is STOP — nothing was written "
                                   "(%4)")
                        .arg(rep.refusedHops)
                        .arg(rep.measuredHops)
                        .arg(barrels)
                        .arg(refusals.join(QStringLiteral(" · ")));
        rep.messages << refusals;
        publishLanes();
        return rep;
    }
    if (rep.refusedHops > 0 || rep.refusedVias > 0) {
        rep.messages << QStringLiteral("the corridor is not clean in STOP: %1 hop(s) of %2 and %3 "
                                       "via(s) of %4 — mode %5 negotiates them hop by hop")
                            .arg(rep.refusedHops)
                            .arg(rep.measuredHops)
                            .arg(rep.refusedVias)
                            .arg(rep.measuredVias)
                            .arg(conflictModeName(options.mode));
        rep.messages << refusals;
    }

    // The WRITE pass. The board now also holds the lanes already written, so a
    // lane is measured against its neighbours for the first time here; a refusal
    // leaves what was written for the CALLER to roll back (`docMutated`).
    QHash<QString, int> laneCount, laneDone;
    for (const Lane& lane : lanes)
        laneCount[lane.info.name] += 1;
    for (Lane& lane : lanes) {
        bool complete = true;
        for (size_t k = 0; k + 1 < lane.pts.size(); ++k) {
            const int hopLayer = (lane.viaIndex >= 0 && int(k) >= lane.viaIndex) ? lane.toLayer
                                                                                : options.layer;
            const LaidSegment ls =
                placeSegmentInMode(doc, lane.pts[k], lane.pts[k + 1], lane.info.width,
                                   lane.info.name, hopLayer, options.mode, false, classes,
                                   rules, matrix);
            if (!ls.accepted) {
                ++rep.writeRefusals;
                lane.info.detail =
                    QStringLiteral("connection %1 of %2, hop %3 refused: %4")
                        .arg(lane.info.connection)
                        .arg(lane.info.connections)
                        .arg(k + 1)
                        .arg(ls.detail);
                complete = false;
                break;
            }
            for (const EntityId id : ls.ids) {
                lane.info.ids.push_back(id);
                rep.created.push_back(id);
            }
            if (ls.carved) {
                ++rep.carveHops;
                rep.carvedArea += ls.carvedArea;
            }
            lane.info.segments += int(ls.ids.size());
            lane.info.length += ls.length;
            ++rep.segments;
            // PCB-M8v — THE BARREL goes on the node where the lane changes layer,
            // in the SAME transaction as the copper it joins: one UNDO takes the
            // tracks and the vias back together.
            if (lane.viaIndex >= 0 && int(k) + 1 == lane.viaIndex) {
                const ViaPlacement vp =
                    placeVia(doc, lane.viaPoint, lane.info.name, options.layer, lane.toLayer,
                             lane.via, classes, rules, matrix, options.mode == ConflictMode::Ignore);
                if (!vp.accepted) {
                    ++rep.writeRefusals;
                    lane.info.detail =
                        QStringLiteral("connection %1 of %2: the via at guide point %3 was refused "
                                       "(%4)")
                            .arg(lane.info.connection)
                            .arg(lane.info.connections)
                            .arg(lane.changeAt + 1)
                            .arg(vp.detail);
                    complete = false;
                    break;
                }
                lane.info.vias += 1;
                lane.info.viaIds.push_back(vp.id);
                rep.vias += 1;
                rep.viasCreated.push_back(vp.id);
                if (vp.carved) {
                    ++rep.carveVias;
                    rep.carvedArea += vp.carvedArea;
                }
            }
        }
        if (!complete) {
            ++rep.netsRefused;
            rep.error = QStringLiteral("net %1, connection %2 of %3 could not be laid (%4); %5 "
                                       "segment(s) are in the document and the caller must roll the "
                                       "transaction back — no half-bundle is left as a result")
                            .arg(lane.info.name)
                            .arg(lane.info.connection)
                            .arg(lane.info.connections)
                            .arg(lane.info.detail)
                            .arg(rep.created.size());
            rep.written = !rep.created.empty();
            publishLanes();
            return rep;
        }
        lane.info.routed = true;
        ++rep.connectionsRouted;
        if (++laneDone[lane.info.name] == laneCount[lane.info.name])
            ++rep.netsRouted;
        rep.length += lane.info.length;
        rep.corners += lane.info.corners;
    }
    rep.written = true;

    // ------------------------------------------------- gloss at arrival
    // PCB-M8v — a lane that CHANGES LAYER is not glossed: the gloss merges
    // collinear joints and replaces a bending node by its chord, and it does not
    // know that a barrel is nailed to one node — the via would be left hanging off
    // the copper it joins. The skip is COUNTED and named per lane in the report,
    // never silent.
    std::vector<EntityId> glossable;
    for (const Lane& lane : lanes) {
        if (lane.changesLayer()) {
            ++rep.glossSkipped;
            continue;
        }
        glossable.insert(glossable.end(), lane.info.ids.begin(), lane.info.ids.end());
    }
    if (options.gloss && !glossable.empty()) {
        const GlossReport g = glossBoard(doc, glossable, classes, rules, matrix);
        rep.gloss = g;
        rep.glossRan = true;
        for (Lane& lane : lanes) {
            // The gloss deletes the segments it merged, so a lane's copper is
            // measured by the ids it still owns.
            if (lane.changesLayer()) {
                lane.info.glossedLength = lane.info.length;
                continue;
            }
            std::vector<EntityId> alive;
            for (const EntityId id : lane.info.ids) {
                if (doc.entity(id))
                    alive.push_back(id);
            }
            lane.info.glossedLength =
                measureCopper(doc, lane.info.name, options.layer, &alive).length;
        }
    } else {
        for (Lane& lane : lanes)
            lane.info.glossedLength = lane.info.length;
    }

    // ------------------------------------------------- is the net actually JOINED?
    // Measured ONCE per net and copied onto every lane that carries it: a chain
    // is joined when the NET has no edge left, not when one of its links looks
    // right on its own.
    QHash<QString, int> edgesAfter;
    for (const QString& net : nets) {
        const RatsnestReport rn = computeRatsnest(doc, net);
        int e = -1;
        for (const RatsnestNet& n : rn.netsDetail) {
            if (n.name == net)
                e = n.edges;
        }
        edgesAfter.insert(net, e);
    }
    for (Lane& lane : lanes) {
        lane.info.edgesAfter = edgesAfter.value(lane.info.name, -1);
        lane.info.connected = lane.info.edgesAfter == 0;
        if (!lane.info.connected) {
            rep.messages << QStringLiteral("NET %1, connection %2 of %3: the lane is written but "
                                           "the ratsnest still misses %4 connection(s) — the "
                                           "copper does NOT join the pads")
                                .arg(lane.info.name)
                                .arg(lane.info.connection)
                                .arg(lane.info.connections)
                                .arg(lane.info.edgesAfter);
        }
    }

    rep.after = stats(nets);
    rep.ok = true;
    publishLanes();
    return rep;
}

// ------------------------------------------------------------------ the text

QString activeRouteToText(const ActiveRouteReport& r, const QString& source)
{
    QStringList out;
    out << QStringLiteral("ACTIVEROUTE %1 · layer %2 · mode %3")
               .arg(source)
               .arg(r.layer)
               .arg(conflictModeName(r.mode));
    if (!r.error.isEmpty())
        out << QStringLiteral("  %1").arg(r.error);
    out << QStringLiteral("  nets        %1 requested · %2 routed · %3 skipped (already "
                          "complete) · %4 refused")
               .arg(r.netsRequested)
               .arg(r.netsRouted)
               .arg(r.netsSkipped)
               .arg(r.netsRefused);
    out << QStringLiteral("  links       %1 connection(s) to route · %2 laid")
               .arg(r.connections)
               .arg(r.connectionsRouted);
    out << QStringLiteral("  corridor    %1 mm of guide · bundle %2 mm wide · %3 hop(s) measured, "
                          "%4 refused")
               .arg(r.guideLength, 0, 'f', 4)
               .arg(r.bundleWidth, 0, 'f', 4)
               .arg(r.measuredHops)
               .arg(r.refusedHops);
    // PCB-POURS-D — what the corridor will CARVE. Printed only when there is
    // something to carve, so a corridor that meets no pour keeps exactly the report
    // it printed before this card.
    if (r.pourHops > 0 || r.pourVias > 0) {
        QStringList what;
        if (r.pourHops > 0)
            what << QStringLiteral("%1 hop(s)").arg(r.pourHops);
        if (r.pourVias > 0)
            what << QStringLiteral("%1 barrel(s)").arg(r.pourVias);
        out << QStringLiteral("  pour        %1 of this bundle cross a pour that can be carved — "
                              "the fill stops at the clearance the rules ask, exactly as it does "
                              "under one track")
                   .arg(what.join(QStringLiteral(" and ")));
    }
    // What the WRITE pass actually took out of the board. Printed only when something
    // was carved, so a corridor that meets no pour keeps the report it printed before.
    if (r.carveHops > 0 || r.carveVias > 0) {
        QStringList what;
        if (r.carveHops > 0)
            what << QStringLiteral("%1 hop(s)").arg(r.carveHops);
        if (r.carveVias > 0)
            what << QStringLiteral("%1 barrel(s)").arg(r.carveVias);
        out << QStringLiteral("  carve       %1 cut the fill: %2 mm² of copper taken out, "
                              "0 carve(s) refused")
                   .arg(what.join(QStringLiteral(" and ")))
                   .arg(r.carvedArea, 0, 'f', 4);
    }
    // PCB-M8v — the barrels, printed only when the bundle asked for a layer change
    // so a one-layer bundle keeps exactly the report it printed before.
    if (r.measuredVias > 0 || r.vias > 0)
        out << QStringLiteral("  vias        %1 barrel(s) placed · %2 measured before writing · "
                              "%3 refused")
                   .arg(r.vias)
                   .arg(r.measuredVias)
                   .arg(r.refusedVias);
    for (const ActiveRouteNet& n : r.laneDetail) {
        const QString param = n.widthParam.isEmpty() ? QStringLiteral("?") : n.widthParam;
        QString line = QStringLiteral("  lane %1  %2 %3 offset %4 mm · width %5 mm from %6 of %7")
                           .arg(n.lane)
                           .arg(n.name, -14)
                           .arg(QStringLiteral("%1/%2").arg(n.connection).arg(n.connections), -5)
                           .arg(n.offset, 8, 'f', 4)
                           .arg(n.width, 0, 'f', 4)
                           .arg(param, n.widthRule);
        if (n.routed) {
            line += QStringLiteral(" · %1 segment(s), %2 corner(s), %3 mm")
                        .arg(n.segments)
                        .arg(n.corners)
                        .arg(n.length, 0, 'f', 4);
            // PCB-M8v — the lane's stack: WHERE it dived and WHICH rule sized the
            // barrel. A layer change that is not printed is a change nobody can
            // audit.
            if (n.changeLayer > 0) {
                line += QStringLiteral(" · via %1 mm (drill %2 mm) from %3 at guide point %4 · "
                                       "layer %5→%6")
                            .arg(n.viaDiameter, 0, 'f', 4)
                            .arg(n.viaHole, 0, 'f', 4)
                            .arg(n.viaRule.isEmpty() ? QStringLiteral("?") : n.viaRule)
                            .arg(n.changeAt)
                            .arg(n.layer)
                            .arg(n.changeLayer);
                // ISSUE #16 — an INSTANCE size says so, so a barrel reproduced from
                // a board's file is never mistaken for one the rule resolved. The
                // sentence above is unchanged when nothing was asked for.
                if (n.viaSizeSource == QLatin1String("CHANGE VIA"))
                    line += QStringLiteral(" · via size asked for, checked against the rule");
            }
            if (n.glossedLength > 0.0 && std::fabs(n.glossedLength - n.length) > kTol)
                line += QStringLiteral(" → %1 mm after the gloss").arg(n.glossedLength, 0, 'f', 4);
            line += n.connected ? QStringLiteral(" · connected")
                                : QStringLiteral(" · NOT connected (%1 edge(s) left)")
                                       .arg(n.edgesAfter);
        } else {
            line += QStringLiteral(" · %1")
                        .arg(n.detail.isEmpty() ? QStringLiteral("not planned") : n.detail);
        }
        out << line;
    }
    out << QStringLiteral("  copper      %1 mm over %2 segment(s), %3 corner(s)")
               .arg(r.length, 0, 'f', 4)
               .arg(r.segments)
               .arg(r.corners);
    out << QStringLiteral("  before      %1 track(s), %2 corner(s), %3 mm on those nets")
               .arg(r.before.tracks)
               .arg(r.before.corners)
               .arg(r.before.length, 0, 'f', 4);
    out << QStringLiteral("  after       %1 track(s), %2 corner(s), %3 mm on those nets")
               .arg(r.after.tracks)
               .arg(r.after.corners)
               .arg(r.after.length, 0, 'f', 4);
    if (r.glossRan) {
        out << QStringLiteral("  gloss       %1 merge(s), %2 straightening(s), %3 mm saved, "
                              "%4 refusal(s) (clearance %5, pour %6, contact %7, deviation %8)")
                   .arg(r.gloss.merges)
                   .arg(r.gloss.straightenings)
                   .arg(r.gloss.savedLength(), 0, 'f', 4)
                   .arg(r.gloss.refusedClearance + r.gloss.refusedPour + r.gloss.refusedContact
                        + r.gloss.refusedDeviation)
                   .arg(r.gloss.refusedClearance)
                   .arg(r.gloss.refusedPour)
                   .arg(r.gloss.refusedContact)
                   .arg(r.gloss.refusedDeviation);
    }
    if (r.glossSkipped > 0)
        out << QStringLiteral("  gloss skip  %1 lane(s) changing layer — a barrel is nailed to a "
                              "node, so those lanes are left unglossed")
                   .arg(r.glossSkipped);
    for (const QString& m : r.messages)
        out << QStringLiteral("  %1").arg(m);
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
