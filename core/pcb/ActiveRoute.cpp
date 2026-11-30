#include "pcb/ActiveRoute.h"

#include <QJsonObject>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/Drc.h"
#include "pcb/Ratsnest.h"

// PCB-B6 (M8) — see pcb/ActiveRoute.h for the contract. This file is the
// geometry (lane offsets, fan-in/fan-out), the measurement (probe before write)
// and the bookkeeping (what each lane cost, whether it connects).
namespace viki {
namespace pcb {
namespace {

constexpr double kTol = 1e-6; // mm
// The DRC's own tolerance on a probe margin (pcb/Route.cpp carries the same).
constexpr double kDrcEps = 1e-6;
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
};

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

    const auto stats = [&doc, &options](const QStringList& names) {
        BundleStats s;
        s.nets = int(names.size());
        for (const QString& n : names) {
            const CopperMeasure m = measureCopper(doc, n, options.layer, nullptr);
            s.tracks += m.tracks;
            s.corners += m.corners;
            s.length += m.length;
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
    // report and every refusal can say "connection 2 of 5 of NetPIC24F_17".
    QHash<QString, int> ranked;
    for (Lane& lane : lanes)
        lane.info.connection = ++ranked[lane.info.name];

    // ------------------------------------------------------------ the pitch
    // width_i/2 + gap + width_{i+1}/2, asked for, never guessed — BETWEEN TWO
    // DIFFERENT NETS. Two links of the SAME net are one copper, not two lanes:
    // they may share the corridor (a chain that turns a corner would otherwise be
    // pushed out of the very channel its own pads left free), so their pitch is
    // zero and the ratsnest merges them. The rule stays authoritative wherever it
    // has something to say, i.e. between neighbours that are not the same net.
    std::vector<double> pitch(lanes.size(), 0.0);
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
        pitch[i] = lanes[i].info.width / 2.0 + req.mm + options.extraGap
                   + lanes[i + 1].info.width / 2.0;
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
    rep.bundleWidth = (offset.back() + lanes.back().info.width / 2.0)
                      - (offset.front() - lanes.front().info.width / 2.0);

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
        std::vector<Vec2d> stretch;
        trimArc(arc, projectOnArc(arc, lane.info.start), projectOnArc(arc, lane.info.end),
                stretch);
        for (const Vec2d& p : stretch) {
            if ((p - lane.pts.back()).length() > kTol)
                lane.pts.push_back(p);
        }
        if ((lane.info.end - lane.pts.back()).length() > kTol)
            lane.pts.push_back(lane.info.end);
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
            const ClearanceProbe p =
                probeSegment(doc, lane.pts[k], lane.pts[k + 1], lane.info.width, lane.info.name,
                             options.layer, classes, rules, matrix);
            ++rep.measuredHops;
            if (p.measured && p.margin < -kDrcEps) {
                ++rep.refusedHops;
                if (refusals.size() < 12) {
                    refusals << QStringLiteral("NET %1, connection %2 of %3 (lane %4) hop %5: %6 mm "
                                               "to net %7 (%8), %9 mm required by the rules")
                                    .arg(lane.info.name)
                                    .arg(lane.info.connection)
                                    .arg(lane.info.connections)
                                    .arg(lane.info.lane)
                                    .arg(k + 1)
                                    .arg(p.distance, 0, 'f', 4)
                                    .arg(p.netB, p.pair)
                                    .arg(p.required, 0, 'f', 4);
                }
            }
        }
    }
    if (rep.refusedHops > 0 && options.mode == ConflictMode::Stop) {
        rep.error = QStringLiteral("the corridor is not clean: %1 hop(s) of %2 measured would "
                                   "break clearance, and the mode is STOP — nothing was written "
                                   "(%3)")
                        .arg(rep.refusedHops)
                        .arg(rep.measuredHops)
                        .arg(refusals.join(QStringLiteral(" · ")));
        rep.messages << refusals;
        publishLanes();
        return rep;
    }
    if (rep.refusedHops > 0) {
        rep.messages << QStringLiteral("the corridor is not clean in STOP: %1 hop(s) of %2 — mode "
                                       "%3 negotiates them hop by hop")
                            .arg(rep.refusedHops)
                            .arg(rep.measuredHops)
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
            const LaidSegment ls =
                placeSegmentInMode(doc, lane.pts[k], lane.pts[k + 1], lane.info.width,
                                   lane.info.name, options.layer, options.mode, false, classes,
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
            lane.info.segments += int(ls.ids.size());
            lane.info.length += ls.length;
            ++rep.segments;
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
    if (options.gloss && !rep.created.empty()) {
        std::vector<EntityId> scope = rep.created;
        const GlossReport g = glossBoard(doc, scope, classes, rules, matrix);
        rep.gloss = g;
        rep.glossRan = true;
        for (Lane& lane : lanes) {
            // The gloss deletes the segments it merged, so a lane's copper is
            // measured by the ids it still owns.
            std::vector<EntityId> alive;
            for (const EntityId id : lane.info.ids) {
                if (doc.entity(id))
                    alive.push_back(id);
            }
            const CopperMeasure m = measureCopper(doc, lane.info.name, options.layer, &alive);
            lane.info.glossedLength = m.length;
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
    for (const QString& m : r.messages)
        out << QStringLiteral("  %1").arg(m);
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
