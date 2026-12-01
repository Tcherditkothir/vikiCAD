#include "Gloss.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QHash>
#include <QSet>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/Drc.h"
#include "pcb/Polygon.h"

// See Gloss.h for what this is and what it refuses. This file is the mechanism:
// collect the copper once, walk the node graph, and replace a two-segment node by
// its chord only when every guardrail says yes.

namespace viki {
namespace pcb {
namespace {

// A node "touches" copper at 1 µm: one file unit is 2.54e-5 mm, so this is ~39
// units — well below any drafting intent, well above double noise.
constexpr double kTouch = 1e-3;
// Node identity bucket: 0.1 µm. Two track ends meant to meet are written equal in
// the file; the bucket only absorbs the odd rounding of an importer.
constexpr double kQuantum = 1e-4;
// Below this, two segments meeting at a node are collinear — a FAKE corner.
constexpr double kFlatDeg = 1.0;
// One file unit: the DRC's own tolerance on a measurement (pcb/Drc.cpp).
constexpr double kDrcEps = kDrcToleranceMm; // the DRC's own tolerance (pcb/Drc.h)
constexpr int kRefusalSamples = 6;

inline qint64 nodeKey(const Vec2d& p)
{
    const qint64 x = qint64(std::llround(p.x / kQuantum)) & 0xffffffffLL;
    const qint64 y = qint64(std::llround(p.y / kQuantum)) & 0xffffffffLL;
    return (x << 32) | y;
}

inline Vec2d keyPoint(qint64 key)
{
    const qint64 x = qint64(quint32(quint64(key) >> 32));
    const qint64 y = qint64(quint32(quint64(key) & 0xffffffffULL));
    return Vec2d(double(x) * kQuantum, double(y) * kQuantum);
}

double pointSegment(const Vec2d& p, const Vec2d& a, const Vec2d& b)
{
    const Vec2d d = b - a;
    const double len2 = d.lengthSq();
    if (len2 <= 1e-18)
        return (p - a).length();
    double t = (p - a).dot(d) / len2;
    t = std::max(0.0, std::min(1.0, t));
    return (p - (a + d * t)).length();
}

bool segmentsCross(const Vec2d& a, const Vec2d& b, const Vec2d& c, const Vec2d& d)
{
    const double d1 = (d - c).cross(a - c);
    const double d2 = (d - c).cross(b - c);
    const double d3 = (b - a).cross(c - a);
    const double d4 = (b - a).cross(d - a);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

bool pointInPolygon(const Vec2d& p, const std::vector<Vec2d>& poly)
{
    bool inside = false;
    const size_t n = poly.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const Vec2d& pi = poly[i];
        const Vec2d& pj = poly[j];
        if ((pi.y > p.y) != (pj.y > p.y)) {
            const double xi = pi.x + (p.y - pi.y) * (pj.x - pi.x) / (pj.y - pi.y);
            if (p.x < xi)
                inside = !inside;
        }
    }
    return inside;
}

// A piece of copper that is NOT a track of the selection: a pad, a via, an arc, a
// fill (anchors) or a pour region (the gloss's own guardrail, because the DRC
// skips pours).
struct Shape {
    QString role;
    QString net;
    int layer = 0;
    bool circle = false;
    Vec2d center;
    double radius = 0.0;
    std::vector<Vec2d> pts;
    bool closed = false;
    double halfWidth = 0.0;

    bool covers(const Vec2d& p) const
    {
        if (circle)
            return (p - center).length() <= radius + kTouch;
        if (pts.empty())
            return false;
        if (closed && pointInPolygon(p, pts))
            return true;
        for (size_t i = 0; i + 1 < pts.size(); ++i)
            if (pointSegment(p, pts[i], pts[i + 1]) <= kTouch + halfWidth)
                return true;
        return false;
    }

    // Proper crossing of the outline: does the segment a-b go through the copper
    // of this shape's boundary? (A chord drawn inside a void does not.)
    bool outlineCrossedBy(const Vec2d& a, const Vec2d& b) const
    {
        if (circle || pts.size() < 2)
            return false;
        const size_t n = pts.size();
        const size_t last = closed ? n : n - 1;
        for (size_t i = 0; i < last; ++i) {
            const Vec2d& p = pts[i];
            const Vec2d& q = pts[(i + 1) % n];
            if (segmentsCross(a, b, p, q))
                return true;
        }
        return false;
    }
};

struct Seg {
    EntityId id = kInvalidEntityId;
    QString net;
    int layer = 0;
    double width = 0.0;
    Vec2d a, b;
    bool selected = false;
    bool diffPair = false;
    bool glossable = false; // a netted straight track: the only thing this file edits
    bool alive = true;

    double length() const { return (b - a).length(); }
    Vec2d endOf(int i) const { return i == 0 ? a : b; }
};

double angleDeg(const Vec2d& u, const Vec2d& v)
{
    const double lu = u.length();
    const double lv = v.length();
    if (lu <= 0.0 || lv <= 0.0)
        return 0.0;
    double c = u.dot(v) / (lu * lv);
    c = std::max(-1.0, std::min(1.0, c));
    return std::acos(c) * 180.0 / M_PI;
}

// The shared endpoint of two segments, from the CLOSEST pair of ends (so a
// rounding of the importer does not hide a joint). `far1`/`far2` are the other
// ends — the chord candidate is far1→far2.
bool sharedNode(const Seg& s1, const Seg& s2, Vec2d& node, Vec2d& far1, Vec2d& far2)
{
    double best = std::numeric_limits<double>::max();
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) {
            const Vec2d p1 = s1.endOf(i);
            const Vec2d p2 = s2.endOf(j);
            const double d = (p1 - p2).length();
            if (d < best) {
                best = d;
                node = (p1 + p2) * 0.5;
                far1 = s1.endOf(1 - i);
                far2 = s2.endOf(1 - j);
            }
        }
    return best <= kTouch;
}

struct Counts {
    int segments = 0;
    int corners = 0;     // bends (> 1° off straight)
    int joints = 0;      // collinear joints (fake corners)
    int freeCorners = 0; // bends with nothing but the two segments at the node
    double length = 0.0;
};

class Glosser {
public:
    Glosser(Document& doc, const std::vector<EntityId>& objects, const NetClassSet& classes,
            const RuleLibrary& rules, const ClearanceMatrix& matrix, const GlossOptions& options)
        : m_doc(doc)
        , m_classes(classes)
        , m_rules(rules)
        , m_matrix(matrix)
        , m_options(options)
    {
        for (const EntityId id : objects)
            m_selected.insert(id);
        collect();
    }

    GlossReport run();

private:
    void collect();
    void readDiffPairs();
    QString anchorAt(const Vec2d& p, const Seg& s1, const Seg& s2) const;
    const Shape* crossedPour(const Vec2d& a, const Vec2d& b, const QString& net, int layer) const;
    bool interiorContact(const Seg& s1, const Seg& s2, const Vec2d& p1, const Vec2d& p2) const;
    Counts countSelected() const;
    QSet<qint64> anchorNodes() const;
    bool stillFree(const Vec2d& node, const Seg& s1, const Seg& s2) const;
    int applyPass(GlossReport& rep);
    static void noteRefusal(GlossReport& rep, const QString& text);

    Document& m_doc;
    const NetClassSet& m_classes;
    const RuleLibrary& m_rules;
    const ClearanceMatrix& m_matrix;
    const GlossOptions m_options;

    QSet<EntityId> m_selected;
    std::vector<Seg> m_segs;      // one per straight track of the document
    std::vector<Shape> m_anchors; // pads, vias, arcs, fills
    std::vector<Shape> m_pours;   // region outlines (the DRC cannot see them)
    QSet<QString> m_pairNets;
    QStringList m_pairNames;
};

void Glosser::collect()
{
    for (EntityId id : m_doc.drawOrder()) {
        const Entity* e = m_doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (role.isEmpty())
            continue;
        const QString net = x.value(QStringLiteral("pcb.net")).toString();
        const int layer = x.value(QStringLiteral("pcb.layer")).toInt(0);

        Shape sh;
        sh.role = role;
        sh.net = net;
        sh.layer = layer;
        if (const auto* c = dynamic_cast<const CircleEntity*>(e)) {
            sh.circle = true;
            sh.center = c->center();
            sh.radius = c->radius();
        } else if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
            sh.halfWidth = p->width() / 2.0;
            sh.closed = p->isClosed();
            for (const PolyVertex& v : p->vertices())
                sh.pts.push_back(v.pos);
        } else {
            continue;
        }

        if (role == QLatin1String("track")) {
            // Only a STRAIGHT track (two ends) is a gloss segment. A multi-vertex
            // polyline tagged as a track is left alone and counted as scope.
            if (sh.circle || sh.pts.size() != 2)
                continue;
            Seg s;
            s.id = id;
            s.net = net;
            s.layer = layer;
            s.width = sh.halfWidth * 2.0;
            s.a = sh.pts[0];
            s.b = sh.pts[1];
            s.selected = m_selected.contains(id);
            // A net-less track is mechanical/overlay artwork, not a route: it is
            // kept here so that it ANCHORS the nodes it touches, but it is never
            // glossed and never merged with anything.
            s.glossable = !net.isEmpty();
            m_segs.push_back(s);
            continue;
        }
        if (role == QLatin1String("region") || role == QLatin1String("region_hole")) {
            m_pours.push_back(std::move(sh));
            continue;
        }
        if (role == QLatin1String("pad") || role == QLatin1String("via")
            || role == QLatin1String("arc") || role == QLatin1String("fill"))
            m_anchors.push_back(std::move(sh));
    }
    readDiffPairs();
}

void Glosser::readDiffPairs()
{
    for (const NetClass& c : m_classes.classes) {
        if (c.kind != ClassKind::DifferentialPair || c.superClass)
            continue;
        if (c.members.size() < 2)
            continue;
        for (const QString& m : c.members)
            m_pairNets.insert(m);
        m_pairNames.append(QStringLiteral("%1: %2").arg(c.name, c.members.join(QStringLiteral(" / "))));
    }
    for (Seg& s : m_segs)
        s.diffPair = m_pairNets.contains(s.net);
}

// Two Altium layer numbers can share copper: the same layer, or either one being
// the multi-layer pad code 74. Clearance — and therefore anchoring — is a
// PER-LAYER question; a silkscreen line crossing a track in 2D is not a contact.
inline bool layerShared(int a, int b)
{
    return a == b || a == 74 || b == 74;
}

QString Glosser::anchorAt(const Vec2d& p, const Seg& s1, const Seg& s2) const
{
    for (const Shape& sh : m_anchors) {
        if (!layerShared(sh.layer, s1.layer))
            continue;
        if (sh.covers(p))
            return sh.role;
    }
    for (const Seg& s : m_segs) {
        if (!s.alive || s.id == s1.id || s.id == s2.id || s.layer != s1.layer)
            continue;
        if (pointSegment(p, s.a, s.b) <= kTouch)
            return QStringLiteral("track");
    }
    return QString();
}

const Shape* Glosser::crossedPour(const Vec2d& a, const Vec2d& b, const QString& net,
                                  int layer) const
{
    for (const Shape& sh : m_pours) {
        if (sh.role != QLatin1String("region"))
            continue;
        if (sh.layer != layer || sh.net == net)
            continue;
        if (sh.outlineCrossedBy(a, b))
            return &sh;
    }
    return nullptr;
}

// Copper OTHER than the two segments touching them anywhere except at the
// chord's two ends. Such a contact is a junction that the chord would abandon:
// a T-junction track, a pad of the same net the route passes over, a via. The
// gloss refuses rather than silently detaching it.
bool Glosser::interiorContact(const Seg& s1, const Seg& s2, const Vec2d& p1,
                              const Vec2d& p2) const
{
    const auto away = [&](const Vec2d& q) {
        return (q - p1).length() > kTouch && (q - p2).length() > kTouch;
    };
    const Seg* pair[2] = {&s1, &s2};

    for (const Seg& b : m_segs) {
        if (!b.alive || b.id == s1.id || b.id == s2.id || b.layer != s1.layer)
            continue;
        // A neighbour of the chain shares an end with the chord: that copper stays.
        if (!away(b.a) || !away(b.b))
            continue;
        for (const Seg* t : pair) {
            const double d =
                std::min({pointSegment(b.a, t->a, t->b), pointSegment(b.b, t->a, t->b),
                          pointSegment(t->a, b.a, b.b), pointSegment(t->b, b.a, b.b)});
            if (segmentsCross(b.a, b.b, t->a, t->b) || d <= kTouch)
                return true;
        }
    }

    for (const Shape& sh : m_anchors) {
        if (!layerShared(sh.layer, s1.layer))
            continue;
        for (const Seg* t : pair) {
            if (sh.circle) {
                const Vec2d d = t->b - t->a;
                const double len2 = d.lengthSq();
                const double u =
                    len2 > 0.0 ? std::max(0.0, std::min(1.0, (sh.center - t->a).dot(d) / len2))
                               : 0.0;
                const Vec2d q = t->a + d * u;
                if ((q - sh.center).length() <= sh.radius + kTouch && away(q) && away(sh.center))
                    return true;
                continue;
            }
            // A pad or arc that touches a track has a vertex on it (or the track
            // starts inside it); both cases are tested.
            for (const Vec2d& v : sh.pts) {
                if (away(v) && pointSegment(v, t->a, t->b) <= kTouch + sh.halfWidth)
                    return true;
            }
            if (sh.closed) {
                for (int k = 0; k < 2; ++k) {
                    const Vec2d q = t->endOf(k);
                    if (away(q) && pointInPolygon(q, sh.pts))
                        return true;
                }
            }
        }
    }
    return false;
}

Counts Glosser::countSelected() const
{
    Counts c;
    QHash<qint64, std::vector<int>> inc;
    for (int i = 0; i < int(m_segs.size()); ++i) {
        const Seg& s = m_segs[size_t(i)];
        if (!s.alive || !s.selected || !s.glossable)
            continue;
        c.segments += 1;
        c.length += s.length();
        inc[nodeKey(s.a)].push_back(i);
        inc[nodeKey(s.b)].push_back(i);
    }
    for (auto it = inc.constBegin(); it != inc.constEnd(); ++it) {
        if (it.value().size() != 2)
            continue;
        const Seg& s1 = m_segs[size_t(it.value()[0])];
        const Seg& s2 = m_segs[size_t(it.value()[1])];
        if (s1.id == s2.id)
            continue;
        if (s1.net != s2.net || s1.layer != s2.layer || std::abs(s1.width - s2.width) > 1e-9)
            continue;
        Vec2d node, far1, far2;
        if (!sharedNode(s1, s2, node, far1, far2))
            continue;
        const double ang = angleDeg(far1 - node, far2 - node);
        if (ang <= kFlatDeg)
            continue; // doubling back: not a joint at all
        if (ang >= 180.0 - kFlatDeg) {
            c.joints += 1;
            continue;
        }
        c.corners += 1;
        if (anchorAt(node, s1, s2).isEmpty())
            c.freeCorners += 1;
    }
    return c;
}

QSet<qint64> Glosser::anchorNodes() const
{
    QSet<qint64> out;
    QHash<qint64, std::vector<int>> inc;
    for (int i = 0; i < int(m_segs.size()); ++i) {
        const Seg& s = m_segs[size_t(i)];
        if (!s.alive || !s.selected || !s.glossable)
            continue;
        inc[nodeKey(s.a)].push_back(i);
        inc[nodeKey(s.b)].push_back(i);
    }
    for (auto it = inc.constBegin(); it != inc.constEnd(); ++it) {
        if (it.value().size() < 2)
            continue;
        const Vec2d p = keyPoint(it.key());
        // Anchor test against everything except the segments that meet here; a
        // node with three or more selected segments is a junction and anchors
        // itself, so it is reported as an anchor with the label "junction".
        const Seg& s1 = m_segs[size_t(it.value()[0])];
        const Seg& s2 = m_segs[size_t(it.value()[1])];
        if (!anchorAt(p, s1, s2).isEmpty())
            out.insert(it.key());
    }
    return out;
}

bool Glosser::stillFree(const Vec2d& node, const Seg& s1, const Seg& s2) const
{
    int atNode = 0;
    for (const Seg& s : m_segs) {
        if (!s.alive)
            continue;
        if (s.id == s1.id || s.id == s2.id) {
            ++atNode;
            continue;
        }
        if (pointSegment(node, s.a, s.b) <= kTouch)
            return false;
    }
    return atNode == 2;
}

void Glosser::noteRefusal(GlossReport& rep, const QString& text)
{
    if (int(rep.refusals.size()) < kRefusalSamples)
        rep.refusals.append(text);
}

int Glosser::applyPass(GlossReport& rep)
{
    struct Candidate {
        int i = 0, j = 0;
        qint64 node = 0;
        double saving = 0.0;
        bool flat = false;
    };

    // Incidence over EVERY live track, not only the selection: a node where an
    // unselected track arrives is a junction, and cutting it would move copper
    // the caller did not ask about.
    QHash<qint64, std::vector<int>> inc;
    for (int i = 0; i < int(m_segs.size()); ++i) {
        const Seg& s = m_segs[size_t(i)];
        if (!s.alive)
            continue;
        inc[nodeKey(s.a)].push_back(i);
        inc[nodeKey(s.b)].push_back(i);
    }

    std::vector<Candidate> cands;
    for (auto it = inc.constBegin(); it != inc.constEnd(); ++it) {
        if (it.value().size() != 2)
            continue;
        const int i = it.value()[0];
        const int j = it.value()[1];
        const Seg& s1 = m_segs[size_t(i)];
        const Seg& s2 = m_segs[size_t(j)];
        if (s1.id == s2.id)
            continue;
        if (!s1.selected || !s2.selected)
            continue;
        if (!s1.glossable || !s2.glossable)
            continue; // net-less artwork is never a route
        if (s1.diffPair || s2.diffPair)
            continue; // left intact; the scope report names the pair
        if (s1.net != s2.net || s1.layer != s2.layer || std::abs(s1.width - s2.width) > 1e-9)
            continue;
        Vec2d node, far1, far2;
        if (!sharedNode(s1, s2, node, far1, far2))
            continue;
        const double ang = angleDeg(far1 - node, far2 - node);
        if (ang <= kFlatDeg)
            continue; // doubling back
        const bool flat = ang >= 180.0 - kFlatDeg;
        if (!m_options.straightenCorners && !flat)
            continue; // MERGE mode: collinear joints only
        const double oldLen = (far1 - node).length() + (node - far2).length();
        const double newLen = (far1 - far2).length();
        if (newLen <= kTouch)
            continue; // the track would vanish
        if (oldLen - newLen < -1e-12)
            continue; // cannot happen (triangle inequality); numeric guard
        if (m_options.maxDeviation > 0.0 && !flat
            && pointSegment(node, far1, far2) > m_options.maxDeviation) {
            rep.refusedDeviation += 1; // the chord would leave the route's corridor
            continue;
        }
        if (!anchorAt(node, s1, s2).isEmpty())
            continue;

        Candidate c;
        c.i = i;
        c.j = j;
        c.node = it.key();
        c.saving = oldLen - newLen;
        c.flat = flat;
        cands.push_back(c);
    }

    // Biggest saving first: the chord that wins the most length is the one a
    // retrace would try first, and taking it first leaves the smaller ones to be
    // re-evaluated against the updated graph.
    std::sort(cands.begin(), cands.end(),
              [](const Candidate& x, const Candidate& y) { return x.saving > y.saving; });

    int applied = 0;
    for (const Candidate& c : cands) {
        Seg& s1 = m_segs[size_t(c.i)];
        Seg& s2 = m_segs[size_t(c.j)];
        if (!s1.alive || !s2.alive)
            continue; // consumed by a bigger candidate this pass
        Vec2d node, far1, far2;
        if (!sharedNode(s1, s2, node, far1, far2))
            continue;
        if (nodeKey(node) != c.node)
            continue;
        if (!stillFree(node, s1, s2))
            continue;

        const QString where = QStringLiteral("(%1,%2) net %3")
                                  .arg(node.x, 0, 'f', 3)
                                  .arg(node.y, 0, 'f', 3)
                                  .arg(s1.net);
        if (interiorContact(s1, s2, far1, far2)) {
            rep.refusedContact += 1;
            noteRefusal(rep, QStringLiteral("corner at %1: another copper object touches the "
                                            "removed segments — cutting there would detach it")
                                 .arg(where));
            continue;
        }
        // PCB-POURS-EXPORT — A CHORD THAT ENTERS A POUR IS CARVED, not refused.
        // The fill is the plane's copper: the chord cuts its own channel through it
        // at the clearance the board's rules ask for, and the carve survives the
        // export (io/PcbDocWriter.cpp writes the carved Regions6). So the clearance
        // guardrail is asked OBJECT BY OBJECT (pcb::blockingCopper, the same chain
        // the router uses): a pour that can be carved is not an obstacle, anything
        // else — a track, a pad, a pour this document cannot carve — is, and the
        // refusal names it exactly as before. Nothing is written before that answer.
        const Shape* pour = crossedPour(far1, far2, s1.net, s1.layer);
        QString carveWhy;
        bool mayCarve = pour != nullptr;
        bool blockedByOther = false;
        for (const BlockingCopper& bc :
             blockingCopper(m_doc, far1, far2, s1.width, s1.net, s1.layer, m_classes, m_rules,
                            m_matrix)) {
            if (bc.margin >= -kDrcEps)
                break; // worst first: past the first one that fits, nothing blocks
            const bool isPour =
                bc.role == QLatin1String("region") || bc.role == QLatin1String("region_hole");
            if (isPour) {
                if (pourCanBeCarved(m_doc, bc.id, &carveWhy)) {
                    mayCarve = true;
                    continue;
                }
                rep.refusedPour += 1;
                noteRefusal(rep, QStringLiteral("corner at %1: %2 is a pour that cannot be "
                                                "carved — %3")
                                     .arg(where, bc.label.isEmpty() ? bc.net : bc.label, carveWhy));
                blockedByOther = true;
                break;
            }
            rep.refusedClearance += 1;
            noteRefusal(rep,
                        QStringLiteral("corner at %1: chord leaves %2 mm to net %3 (%4 < %5 mm)")
                            .arg(where)
                            .arg(bc.distance, 0, 'f', 4)
                            .arg(bc.net.isEmpty() ? QStringLiteral("no net") : bc.net)
                            .arg(bc.pair)
                            .arg(bc.required, 0, 'f', 4));
            blockedByOther = true;
            break;
        }
        if (blockedByOther)
            continue;

        auto* poly = dynamic_cast<PolylineEntity*>(m_doc.beginModify(s1.id));
        if (!poly) {
            m_doc.endModify(s1.id);
            continue;
        }
        const Vec2d legA = s1.a;
        const Vec2d legB = s1.b;
        poly->setVertices({PolyVertex{far1, 0.0}, PolyVertex{far2, 0.0}});
        m_doc.endModify(s1.id);

        // The chord is written; if it enters a pour, the fill is cut around it now.
        // `s2` is still there while the carve runs, so a pour that cannot be carved
        // is undone by putting THIS leg's two ends back — no entity id is churned and
        // the document never carries copper inside a fill nothing cut.
        if (mayCarve) {
            const ZoneRules zr{m_classes, m_rules, m_matrix};
            const CarveReport carved = carvePoursAround(m_doc, zr, s1.id);
            if (carved.zones == 0 && !carved.messages.isEmpty()) {
                if (auto* back = dynamic_cast<PolylineEntity*>(m_doc.beginModify(s1.id))) {
                    back->setVertices({PolyVertex{legA, 0.0}, PolyVertex{legB, 0.0}});
                }
                m_doc.endModify(s1.id);
                rep.refusedPour += 1;
                noteRefusal(rep, QStringLiteral("corner at %1: the pour on layer %2 cannot be "
                                                "carved — %3")
                                     .arg(where)
                                     .arg(s1.layer)
                                     .arg(carved.messages.join(QLatin1String(", "))));
                continue;
            }
            if (carved.zones > 0) {
                rep.carvedPour += 1;
                rep.carvedArea += carved.removed;
                for (const QString& m : carved.messages)
                    rep.carveNotes << m;
            }
        }

        m_doc.removeEntity(s2.id);

        s1.a = far1;
        s1.b = far2;
        s2.alive = false;
        if (c.flat)
            rep.merges += 1;
        else
            rep.straightenings += 1;
        rep.deleted.push_back(s2.id);
        ++applied;
    }
    return applied;
}

GlossReport Glosser::run()
{
    GlossReport rep;

    // ---------------------------------------------------------------- scope
    rep.selectedObjects = int(m_selected.size());
    for (EntityId id : m_selected) {
        const Entity* e = m_doc.entity(id);
        if (!e) {
            rep.other += 1;
            continue;
        }
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (role == QLatin1String("via")) {
            rep.vias += 1; // anchors: the gloss does not move a via (v1)
            continue;
        }
        if (role != QLatin1String("track")) {
            rep.other += 1;
            continue;
        }
        const QString net = x.value(QStringLiteral("pcb.net")).toString();
        const auto* poly = dynamic_cast<const PolylineEntity*>(e);
        if (net.isEmpty() || !poly || poly->vertices().size() != 2) {
            rep.other += 1; // net-less artwork, or a multi-vertex polyline tagged track
            continue;
        }
        rep.tracks += 1;
    }
    if (rep.selectedObjects == 0) {
        rep.warnings.append(QStringLiteral("nothing was selected — build a selection with "
                                           "QUERY SELECT <expression> (or PCBGLOSS WHERE "
                                           "<expression>)"));
        return rep;
    }
    if (!m_doc.inTransaction()) {
        rep.warnings.append(QStringLiteral("no transaction is open: the gloss mutates nothing "
                                           "(the caller wraps it in one TransactionScope so a "
                                           "single UNDO restores the document)"));
        return rep;
    }
    if (m_rules.empty() || m_classes.empty())
        rep.warnings.append(QStringLiteral("the document carries no design model: the clearance "
                                           "guardrail answers nothing, so every chord is accepted "
                                           "on geometry alone — PCBRULES FILE <board.PcbDoc> gives "
                                           "the model back"));

    // Differential pairs first: they decide which tracks are out of reach, and
    // the report must say so even when nothing else changes.
    for (const Seg& s : m_segs) {
        if (s.selected && s.diffPair)
            rep.diffPairTracks += 1;
    }
    rep.differentialPairs = m_pairNames;
    if (!m_pairNames.isEmpty() && rep.diffPairTracks > 0) {
        rep.warnings.append(
            QStringLiteral("%1 selected track(s) belong to a declared differential pair and were "
                           "left INTACT: retracing one net of a pair alone would unpair it, and "
                           "keeping the coupling is M7b's work")
                .arg(rep.diffPairTracks));
    }

    // ------------------------------------------------------------- the work
    const Counts before = countSelected();
    rep.segmentsBefore = before.segments;
    rep.cornersBefore = before.corners;
    rep.jointsBefore = before.joints;
    rep.freeCornersBefore = before.freeCorners;
    rep.lengthBefore = before.length;
    const QSet<qint64> anchorsBefore = anchorNodes();
    rep.anchorsBefore = int(anchorsBefore.size());
    rep.maxDeviation = m_options.maxDeviation;

    for (int pass = 0; pass < std::max(1, m_options.maxPasses); ++pass) {
        const int applied = applyPass(rep);
        rep.passes = pass + 1;
        if (applied == 0)
            break;
    }

    const Counts after = countSelected();
    rep.segmentsAfter = after.segments;
    rep.cornersAfter = after.corners;
    rep.jointsAfter = after.joints;
    rep.freeCornersAfter = after.freeCorners;
    rep.lengthAfter = after.length;
    const QSet<qint64> anchorsAfter = anchorNodes();
    rep.anchorsAfter = int(anchorsAfter.size());
    rep.anchorsPreserved = (anchorsBefore == anchorsAfter);

    if (!rep.anchorsPreserved)
        rep.warnings.append(QStringLiteral("the anchor nodes are NOT the same before and after — "
                                           "this is a bug, the gloss must report it rather than "
                                           "let it pass"));

    // A gloss that cannot improve must SAY so instead of looking like it worked.
    if (rep.merges == 0 && rep.straightenings == 0) {
        if (before.segments == 0)
            rep.warnings.append(
                QStringLiteral("the scope holds no netted straight track (net-less artwork and "
                               "non-track objects are not routes) — nothing to gloss"));
        else if (rep.freeCornersBefore == 0 && before.joints == 0)
            rep.warnings.append(QStringLiteral("no reachable corner: every node of the selection "
                                               "is an anchor (pad, via, arc, fill or another "
                                               "track) — nothing was changed"));
        else
            rep.warnings.append(QStringLiteral("every candidate was refused by a guardrail — "
                                               "nothing was changed"));
    }
    return rep;
}

} // namespace

GlossReport glossBoard(Document& doc, const std::vector<EntityId>& objects,
                       const NetClassSet& classes, const RuleLibrary& rules,
                       const ClearanceMatrix& matrix, const GlossOptions& options)
{
    Glosser g(doc, objects, classes, rules, matrix, options);
    return g.run();
}

QString glossToText(const GlossReport& r, const QString& source)
{
    QStringList out;
    out << QStringLiteral("Gloss of %1").arg(source);
    out << QStringLiteral("  scope       %1 object(s): %2 track(s) editable, %3 via(s) (anchors, "
                          "not moved), %4 other object(s)")
               .arg(r.selectedObjects)
               .arg(r.tracks)
               .arg(r.vias)
               .arg(r.other);
    out << QStringLiteral("  segments    %1 → %2  (%3%4)")
               .arg(r.segmentsBefore)
               .arg(r.segmentsAfter)
               .arg(r.removedSegments() > 0 ? QStringLiteral("-") : QString())
               .arg(std::abs(r.removedSegments()));
    out << QStringLiteral("  corners     %1 → %2  (free: %3 → %4, collinear joints: %5 → %6)")
               .arg(r.cornersBefore)
               .arg(r.cornersAfter)
               .arg(r.freeCornersBefore)
               .arg(r.freeCornersAfter)
               .arg(r.jointsBefore)
               .arg(r.jointsAfter);
    out << QStringLiteral("  length      %1 mm → %2 mm  (%3%4 mm)")
               .arg(r.lengthBefore, 0, 'f', 3)
               .arg(r.lengthAfter, 0, 'f', 3)
               .arg(r.savedLength() < 0.0 ? QStringLiteral("+") : QStringLiteral("-"))
               .arg(std::abs(r.savedLength()), 0, 'f', 3);
    out << QStringLiteral("  done        %1 collinear joint(s) merged, %2 bend(s) replaced by "
                          "their chord, in %3 pass(es)")
               .arg(r.merges)
               .arg(r.straightenings)
               .arg(r.passes);
    out << QStringLiteral("  refused     %1 clearance, %2 pour crossing, %3 interior contact, "
                          "%4 beyond the %5 mm deviation cap")
               .arg(r.refusedClearance)
               .arg(r.refusedPour)
               .arg(r.refusedContact)
               .arg(r.refusedDeviation)
               .arg(r.maxDeviation > 0.0 ? QString::number(r.maxDeviation, 'f', 2)
                                        : QStringLiteral("(none)"));
    out << QStringLiteral("  topology    anchor nodes %1 → %2 (%3)")
               .arg(r.anchorsBefore)
               .arg(r.anchorsAfter)
               .arg(r.anchorsPreserved ? QStringLiteral("preserved")
                                       : QStringLiteral("NOT PRESERVED"));
    if (r.carvedPour > 0)
        out << QStringLiteral("  carved      %1 chord(s) cut the fill: %2 mm² of pour copper "
                              "taken out")
                   .arg(r.carvedPour)
                   .arg(r.carvedArea, 0, 'f', 4);
    for (const QString& s : r.carveNotes)
        out << QStringLiteral("  carve: %1").arg(s);
    if (r.differentialPairs.isEmpty())
        out << QStringLiteral("  diff pairs  none declared by the design model");
    else
        out << QStringLiteral("  diff pairs  %1 left intact: %2")
                   .arg(r.diffPairTracks)
                   .arg(r.differentialPairs.join(QStringLiteral(" · ")));
    for (const QString& s : r.refusals)
        out << QStringLiteral("  refused: %1").arg(s);
    for (const QString& w : r.warnings)
        out << QStringLiteral("  warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
