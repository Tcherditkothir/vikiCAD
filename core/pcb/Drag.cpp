#include "pcb/Drag.h"

#include <algorithm>
#include <cmath>

#include <QJsonArray>
#include <QJsonObject>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "geom/GeomUtil.h"
#include "geom/Xform2d.h"
#include "pcb/CrossSelect.h"
#include "pcb/Drc.h"
#include "pcb/Ratsnest.h"
#include "pcb/Route.h"
#include "render/HitTest.h"

namespace viki {
namespace pcb {
namespace {

constexpr double kSamePoint = 1e-9;

QString roleOf(const Entity& e)
{
    return e.extra().value(QStringLiteral("pcb.role")).toString();
}
QString netOf(const Entity& e)
{
    return e.extra().value(QStringLiteral("pcb.net")).toString();
}
int layerOf(const Entity& e)
{
    return e.extra().value(QStringLiteral("pcb.layer")).toInt(0);
}

// A straight track: role "track" and exactly two vertices. Anything else is not
// something a drag can bend, and saying so is better than bending it wrongly.
const PolylineEntity* straightTrack(const Entity* e)
{
    if (!e || roleOf(*e) != QLatin1String("track"))
        return nullptr;
    const auto* p = dynamic_cast<const PolylineEntity*>(e);
    if (!p || p->vertices().size() != 2)
        return nullptr;
    return p;
}

// Every distinct id, in document draw order.
void addUnique(std::vector<EntityId>& ids, EntityId id)
{
    if (std::find(ids.begin(), ids.end(), id) == ids.end())
        ids.push_back(id);
}

QString objectLabel(const QString& net, int layer)
{
    return QStringLiteral("%1 on layer %2")
        .arg(net.isEmpty() ? QStringLiteral("(no net)") : net)
        .arg(layer);
}

// The component TABLE's origin follows the part. `pcb_components` rows carry the
// Components6 X/Y the .PcbDoc names — the part's origin, not the pad-bbox centre
// the drag computes — and the .PcbDoc WRITER reads that table. A drag that moved
// the pads and left the origin behind would leave the board self-contradictory,
// and the next EXPORTPCBDOC would say so. `Document::setPcbComponents` is
// journaled, so this runs inside the caller's transaction: one undo puts the
// geometry AND the origin back (CommandsCrossSelect::placeAll does the same for
// REPOSITION).
void shiftComponentOrigin(Document& doc, const QString& ref, const Vec2d& delta)
{
    if (ref.isEmpty() || !doc.hasPcbComponents())
        return;
    QJsonObject table = doc.pcbComponents();
    QJsonArray rows = table.value(QStringLiteral("components")).toArray();
    for (int r = 0; r < rows.size(); ++r) {
        QJsonObject row = rows.at(r).toObject();
        if (row.value(QStringLiteral("designator")).toString() != ref)
            continue;
        row[QStringLiteral("x")] = row.value(QStringLiteral("x")).toDouble() + delta.x;
        row[QStringLiteral("y")] = row.value(QStringLiteral("y")).toDouble() + delta.y;
        rows.replace(r, row);
        table[QStringLiteral("components")] = rows;
        doc.setPcbComponents(table);
        return;
    }
}

Vec2d nearestEnd(const PolylineEntity& p, const Vec2d& from, bool& atStart, double& distance)
{
    const Vec2d a = p.vertices()[0].pos;
    const Vec2d b = p.vertices()[1].pos;
    const double da = (a - from).length();
    const double db = (b - from).length();
    atStart = da <= db;
    distance = std::min(da, db);
    return atStart ? a : b;
}

// PCB-UX2 — one net of a ratsnest report, in the two numbers the join guard
// compares. `groups` is what the net's copper is joined into: one group = joined.
const RatsnestNet* netOfReport(const RatsnestReport& r, const QString& net)
{
    for (const RatsnestNet& n : r.netsDetail)
        if (n.name == net)
            return &n;
    return nullptr;
}
int netIslands(const RatsnestReport& r, const QString& net)
{
    const RatsnestNet* n = netOfReport(r, net);
    return n ? n->groups : 0;
}
int netEdges(const RatsnestReport& r, const QString& net)
{
    const RatsnestNet* n = netOfReport(r, net);
    return n ? n->edges : 0;
}

// The refusal the practitioner reads: WHICH net, WHERE, WHICH copper stayed behind
// (object + coordinates), the rule that says so, and the measurement that proves
// it. Nothing was written — the transaction was rolled back.
QString joinRefusal(const DragOutcome& out, const DragPlan& plan, const Vec2d& node)
{
    QStringList stays = plan.anchors;
    if (stays.size() > 3)
        stays = stays.mid(0, 3)
                << QStringLiteral("and %1 more").arg(plan.anchors.size() - 3);
    return QStringLiteral("refused: stretching this end would tear net %1 apart at (%2, %3) — "
                          "%4 cannot follow (the propagation rule carries straight tracks of "
                          "the same net and layer only), and the net measured %5 island(s) "
                          "before, %6 after. Nothing was written: move the anchor, or drag the "
                          "other end of the track")
        .arg(plan.net.isEmpty() ? QStringLiteral("(no net)") : plan.net,
             QString::number(node.x, 'f', 3),
             QString::number(node.y, 'f', 3),
             stays.isEmpty() ? QStringLiteral("copper of that net") : stays.join(QStringLiteral(", ")),
             QString::number(out.join.islandsBefore),
             QString::number(out.join.islandsAfter));
}


} // namespace

const char* dragKindName(DragKind kind)
{
    switch (kind) {
    case DragKind::Component:
        return "component";
    case DragKind::Segment:
        return "segment";
    case DragKind::Endpoint:
        return "endpoint";
    case DragKind::None:
        break;
    }
    return "none";
}

// PCB-20 — the track END under the pointer, if any. The END is a point of the
// copper, not an area, so "nearest end" is a plain distance; equal distances are
// broken the way a copper-aware eye would: a NET-carrying end (real copper that
// means something) before an artwork track's, then the layer painted last. A pad
// or a pour that covers the point does NOT disqualify the end: it is exactly the
// case this claim exists for, and `DragIntent::StretchEnd` is the hand saying it
// means the copper underneath.
namespace {

StretchClaim bestEnd(const Document& doc, const Vec2d& point, double tol)
{
    StretchClaim best;
    double bestDist = 0.0;
    bool bestNet = false;
    int bestRank = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || !doc.entityBounds(*e).inflated(tol).contains(point))
            continue;
        const PolylineEntity* p = straightTrack(e);
        if (!p)
            continue;
        const Layer* layer = doc.layer(e->layerId());
        const int rank = layer ? layer->rank : 0;
        const QString net = netOf(*e);
        const bool carries = !net.isEmpty();
        for (int k = 0; k < 2; ++k) {
            const Vec2d end = p->vertices()[size_t(k)].pos;
            const double d = (end - point).length();
            if (d > tol)
                continue;
            const bool better =
                !best.valid() || d < bestDist - 1e-9
                || (std::abs(d - bestDist) <= 1e-9
                    && ((carries && !bestNet) || (carries == bestNet && rank > bestRank)));
            if (!better)
                continue;
            best.id = id;
            best.net = net;
            best.layer = layerOf(*e);
            best.node = end;
            best.atStart = (k == 0);
            bestDist = d;
            bestNet = carries;
            bestRank = rank;
        }
    }
    return best;
}

// The CLICK's answer, unchanged: what hittest::pickTopmost says, read as a gesture.
DragTarget selectTarget(const Document& doc, const Vec2d& point, double tol)
{
    DragTarget t;

    // The object under the point, with the CLICK priority the board uses
    // (render/HitTest.h): the drag grabs what a click would have selected, so
    // the two gestures cannot disagree about what is under the pointer.
    const EntityId id = hittest::pickTopmost(doc, point, tol);
    const Entity* e = id == kInvalidEntityId ? nullptr : doc.entity(id);
    if (!e)
        return t;

    t.id = id;
    t.net = netOf(*e);
    t.layer = layerOf(*e);
    t.anchor = point;

    // 1. A part: dragging a pad or the designator drags the whole component.
    const QString comp = e->extra().value(QStringLiteral("pcb.comp")).toString();
    if (!comp.isEmpty()) {
        t.kind = DragKind::Component;
        t.ref = comp;
        t.object = comp;
        const std::vector<BoardComponent> comps = boardComponents(doc);
        const BoardComponent* c = findComponent(comps, comp);
        if (!c) {
            t.kind = DragKind::None;
            t.refusal = QStringLiteral("'%1' is tagged pcb.comp but is not a component of the "
                                       "open board")
                            .arg(comp);
        } else {
            t.anchor = c->anchor;
        }
        return t;
    }

    // 2. Copper: a track end if the press is near one, the segment otherwise.
    const QString role = roleOf(*e);
    if (role == QLatin1String("track") || role == QLatin1String("arc")) {
        const auto* p = dynamic_cast<const PolylineEntity*>(e);
        if (!p || p->vertices().size() < 2) {
            t.refusal = QStringLiteral("that %1 is not a polyline: nothing to drag").arg(role);
            return t;
        }
        if (role == QLatin1String("track") && p->vertices().size() == 2) {
            bool atStart = true;
            double d = 0.0;
            const Vec2d end = nearestEnd(*p, point, atStart, d);
            t.kind = d <= tol ? DragKind::Endpoint : DragKind::Segment;
            t.anchor = d <= tol ? end : point;
            t.atStart = atStart;
            t.object = objectLabel(t.net, t.layer);
            return t;
        }
        t.refusal = QStringLiteral("that %1 has %2 vertices: a segment drag bends only a "
                                   "straight track")
                        .arg(role)
                        .arg(p->vertices().size());
        return t;
    }
    if (role == QLatin1String("via")) {
        t.refusal = QStringLiteral("a via is an anchor, not a segment: move the track ends "
                                   "that meet it (PCBDRAG END)");
        return t;
    }
    if (role == QLatin1String("pad")) {
        t.refusal = QStringLiteral("that pad carries no pcb.comp tag: it belongs to no part "
                                   "this board knows");
        return t;
    }
    t.refusal = QStringLiteral("a %1 is not something a drag moves")
                    .arg(role.isEmpty() ? QLatin1String(e->typeName()) : role);
    return t;
}

} // namespace

StretchClaim stretchEndAt(const Document& doc, const Vec2d& point, double tolerance)
{
    return bestEnd(doc, point, tolerance > 0.0 ? tolerance : 1e-3);
}

DragTarget dragTargetAt(const Document& doc, const Vec2d& point, double tolerance,
                        DragIntent intent)
{
    const double tol = tolerance > 0.0 ? tolerance : 1e-3;
    const StretchClaim claim = bestEnd(doc, point, tol);

    // The hand said WHICH claim it means. A press with no end in reach is not an
    // error: it falls through to the click's answer, so the gesture never grabs
    // less than it did before.
    if (intent == DragIntent::StretchEnd && claim.valid()) {
        DragTarget t;
        t.kind = DragKind::Endpoint;
        t.id = claim.id;
        t.net = claim.net;
        t.layer = claim.layer;
        t.anchor = claim.node;
        t.atStart = claim.atStart;
        t.object = objectLabel(claim.net, claim.layer);
        return t;
    }

    DragTarget t = selectTarget(doc, point, tol);
    // The other claim, NAMED. A part drag over a pad that a net ends on is the very
    // gesture that used to tear the copper in silence; from here on the report says
    // where the end is and what grabs it.
    if (claim.valid()
        && !(t.kind == DragKind::Endpoint && t.id == claim.id && t.atStart == claim.atStart))
        t.stretch = claim;
    return t;
}

DragPlan planComponentDrag(const Document& doc, const QString& ref, const Vec2d& from,
                           const Vec2d& to)
{
    DragPlan plan;
    plan.kind = DragKind::Component;
    plan.ref = ref;
    plan.object = ref;
    plan.from = from;
    plan.to = to;
    plan.delta = to - from;
    const std::vector<BoardComponent> comps = boardComponents(doc);
    if (comps.empty()) {
        plan.error = QStringLiteral("the open document carries no pcb.comp tag — open the "
                                    ".PcbDoc this drag is about");
        return plan;
    }
    const BoardComponent* c = findComponent(comps, ref);
    if (!c) {
        QStringList known;
        for (size_t i = 0; i < comps.size() && i < 8; ++i)
            known << comps[i].ref;
        plan.error = QStringLiteral("no component '%1' on the open board%2")
                         .arg(ref, known.isEmpty()
                                       ? QString()
                                       : QStringLiteral(" (it draws %1…)")
                                             .arg(known.join(QLatin1Char(' '))));
        return plan;
    }
    if (plan.delta.length() <= kSamePoint) {
        plan.error = QStringLiteral("the two points are the same: that is a click, not a drag");
        return plan;
    }
    for (const EntityId id : c->entities) {
        DragItem item;
        item.id = id;
        plan.items.push_back(item);
    }
    plan.entities = int(plan.items.size());
    plan.notes << QStringLiteral("%1 entit(ies) of %2 move together: pads and designator, "
                                 "one delta — tracks are NOT stretched")
                      .arg(plan.entities)
                      .arg(ref);
    plan.ok = plan.entities > 0;
    if (!plan.ok)
        plan.error = QStringLiteral("'%1' owns no entity on this board").arg(ref);
    return plan;
}

DragPlan planSegmentDrag(const Document& doc, EntityId track, const Vec2d& from,
                         const Vec2d& to, double tolerance)
{
    DragPlan plan;
    plan.kind = DragKind::Segment;
    plan.from = from;
    plan.to = to;
    plan.delta = to - from;
    // `tolerance` is the CLICK tolerance: a SEGMENT drag is armed by a press on the
    // body, so only the node rule's own tolerance (pcb::kTrackNodeToleranceMm)
    // decides which vertices are the same node. Kept in the signature for the
    // caller's sake, unused here on purpose.
    (void)tolerance;

    const Entity* e = doc.entity(track);
    const PolylineEntity* seg = straightTrack(e);
    if (!seg) {
        plan.error = track == kInvalidEntityId
                         ? QStringLiteral("no track was given")
                         : QStringLiteral("that id is not a straight track (%1)")
                               .arg(e ? QLatin1String(e->typeName()) : QStringLiteral("gone"));
        return plan;
    }
    plan.net = netOf(*e);
    plan.layer = layerOf(*e);
    plan.object = objectLabel(plan.net, plan.layer);
    if (plan.delta.length() <= kSamePoint) {
        plan.error = QStringLiteral("the two points are the same: that is a click, not a drag");
        return plan;
    }

    // The two joints of the segment. At each one: the straight tracks of the SAME
    // net and layer that end there FOLLOW (the route bends), and copper of the
    // same net that cannot follow REFUSES the move — because the drag would
    // detach the route from it and no report would say so. The rule is
    // pcb::trackNodeAt, the same function `PCBTRACKMOVE` and the END gesture ask.
    std::vector<Vec2d> joints{seg->vertices()[0].pos, seg->vertices()[1].pos};
    std::vector<EntityId> followers;
    QStringList refusals;
    for (const Vec2d& joint : joints) {
        const TrackNode node =
            trackNodeAt(doc, joint, plan.net, plan.layer, kTrackNodeToleranceMm, track);
        for (const EntityId id : node.followers)
            addUnique(followers, id);
        for (const EntityId id : node.anchors) {
            const Entity* other = doc.entity(id);
            if (!other)
                continue;
            const QString named = QStringLiteral("%1 at (%2, %3)")
                                      .arg(anchorObjectName(*other))
                                      .arg(joint.x, 0, 'f', 3)
                                      .arg(joint.y, 0, 'f', 3);
            refusals << named;
            plan.anchors << named;
        }
    }
    if (!refusals.isEmpty()) {
        plan.error = QStringLiteral("refused: moving this segment would detach net %1 from %2 "
                                    "— drag that END instead (PCBDRAG END), or move the anchor")
                         .arg(plan.net.isEmpty() ? QStringLiteral("(no net)") : plan.net,
                              refusals.mid(0, 3).join(QStringLiteral("; ")));
        return plan;
    }

    // The segment itself, then every follower whose joint vertex moves.
    DragItem self;
    self.id = track;
    for (const PolyVertex& v : seg->vertices())
        self.polyline.push_back(v.pos + plan.delta);
    plan.items.push_back(self);
    plan.entities = 1;
    for (const EntityId id : followers) {
        const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(id));
        if (!p)
            continue;
        DragItem item;
        item.id = id;
        for (const PolyVertex& v : p->vertices()) {
            Vec2d pos = v.pos;
            for (const Vec2d& joint : joints)
                if ((pos - joint).length() <= kTrackNodeToleranceMm)
                    pos = pos + plan.delta;
            item.polyline.push_back(pos);
        }
        plan.items.push_back(item);
        plan.entities += 1;
    }
    plan.dragged = int(followers.size());
    plan.notes << QStringLiteral("both ends moved by one delta; %1 neighbouring segment(s) of "
                                 "net %2 followed")
                      .arg(plan.dragged)
                      .arg(plan.net.isEmpty() ? QStringLiteral("(no net)") : plan.net);
    plan.ok = true;
    return plan;
}

DragPlan planEndpointDrag(const Document& doc, EntityId track, const Vec2d& from,
                          const Vec2d& to, double tolerance)
{
    DragPlan plan;
    plan.kind = DragKind::Endpoint;
    plan.from = from;
    plan.to = to;
    plan.delta = to - from;
    const double tol = tolerance > 0.0 ? tolerance : 1e-3;

    const Entity* e = doc.entity(track);
    const PolylineEntity* seg = straightTrack(e);
    if (!seg) {
        plan.error = track == kInvalidEntityId
                         ? QStringLiteral("no track was given")
                         : QStringLiteral("that id is not a straight track");
        return plan;
    }
    plan.net = netOf(*e);
    plan.layer = layerOf(*e);
    plan.object = objectLabel(plan.net, plan.layer);
    bool atStart = true;
    double dist = 0.0;
    const Vec2d anchor = nearestEnd(*seg, from, atStart, dist);
    if (dist > tol) {
        plan.error = QStringLiteral("no end of that track is at (%1, %2): the nearest one is "
                                    "%3 mm away")
                         .arg(from.x, 0, 'f', 3)
                         .arg(from.y, 0, 'f', 3)
                         .arg(dist, 0, 'f', 3);
        return plan;
    }
    if (plan.delta.length() <= kSamePoint) {
        plan.error = QStringLiteral("the two points are the same: that is a click, not a drag");
        return plan;
    }

    // The SAME propagation rule as PCBTRACKMOVE — pcb::trackNodeAt, one function,
    // one answer for the typed command and for this gesture. What cannot follow is
    // NAMED in the notes; whether the net actually comes apart is MEASURED at
    // release (performDrag's join guard), so an anchor the copper can afford to
    // leave is not refused on a guess.
    const TrackNode node =
        trackNodeAt(doc, anchor, plan.net, plan.layer, kTrackNodeToleranceMm, track);
    plan.node = anchor;
    std::vector<EntityId> ids;
    addUnique(ids, track);
    for (const EntityId id : node.followers)
        addUnique(ids, id);
    QStringList leftBehind;
    for (const EntityId id : node.anchors) {
        const Entity* other = doc.entity(id);
        if (!other)
            continue;
        const QString named = QStringLiteral("%1 at (%2, %3)")
                                  .arg(anchorObjectName(*other))
                                  .arg(anchor.x, 0, 'f', 3)
                                  .arg(anchor.y, 0, 'f', 3);
        leftBehind << named;
        plan.anchors << named;
    }
    for (const EntityId id : ids) {
        const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(id));
        if (!p)
            continue;
        DragItem item;
        item.id = id;
        for (const PolyVertex& v : p->vertices()) {
            item.polyline.push_back((v.pos - anchor).length() <= kTrackNodeToleranceMm ? to : v.pos);
        }
        plan.items.push_back(item);
        plan.entities += 1;
    }
    plan.dragged = plan.entities - 1;
    plan.notes << QStringLiteral("the end moved; %1 neighbouring segment(s) of net %2 followed")
                      .arg(plan.dragged)
                      .arg(plan.net.isEmpty() ? QStringLiteral("(no net)") : plan.net);
    if (!leftBehind.isEmpty()) {
        plan.notes << QStringLiteral("anchors at the old node (%1): the release REFUSES this end "
                                     "if the net comes apart there, and writes nothing")
                          .arg(leftBehind.join(QStringLiteral(", ")));
    }
    plan.ok = plan.entities > 0;
    if (!plan.ok)
        plan.error = QStringLiteral("nothing moved: no vertex of that track sits on the end");
    return plan;
}

bool applyDrag(Document& doc, const DragPlan& plan, DragPlan* written)
{
    DragPlan out = plan;
    out.ok = false;
    if (!plan.ok) {
        out.error = plan.error.isEmpty() ? QStringLiteral("the plan is not valid") : plan.error;
        if (written)
            *written = out;
        return false;
    }
    if (!doc.inTransaction()) {
        out.error = QStringLiteral("no transaction is open: nothing was moved");
        if (written)
            *written = out;
        return false;
    }
    // Check the whole plan BEFORE writing anything: a plan that is half-applied
    // is worse than a drag that did not happen.
    for (const DragItem& item : plan.items) {
        const Entity* e = doc.entity(item.id);
        if (!e) {
            out.error = QStringLiteral("entity %1 of the plan no longer exists").arg(qint64(item.id));
            if (written)
                *written = out;
            return false;
        }
        if (!item.polyline.empty()) {
            const auto* p = dynamic_cast<const PolylineEntity*>(e);
            if (!p || p->vertices().size() != item.polyline.size()) {
                out.error = QStringLiteral("entity %1 changed shape since the plan was made")
                                .arg(qint64(item.id));
                if (written)
                    *written = out;
                return false;
            }
        }
    }
    int changed = 0;
    for (const DragItem& item : plan.items) {
        Entity* e = doc.beginModify(item.id);
        if (!e) {
            doc.endModify(item.id);
            continue;
        }
        if (item.polyline.empty()) {
            e->transform(Xform2d::translation(plan.delta));
        } else if (auto* p = dynamic_cast<PolylineEntity*>(e)) {
            // Positions only: the bulges (an arc's sweep) belong to the vertex and
            // are not a drag's business, so they are carried over untouched.
            std::vector<PolyVertex> verts = p->vertices();
            for (size_t i = 0; i < verts.size(); ++i)
                verts[i].pos = item.polyline[i];
            p->setVertices(std::move(verts));
        }
        doc.endModify(item.id);
        changed += 1;
    }
    out.ok = changed > 0;
    out.entities = changed;
    if (!out.ok)
        out.error = QStringLiteral("nothing was moved");
    // A part carries its table ORIGIN: the .PcbDoc writer reads `pcb_components`,
    // so leaving it behind would make the board contradict its own pads. Written
    // inside the same transaction (journaled), so one undo still restores all.
    if (out.ok && plan.kind == DragKind::Component)
        shiftComponentOrigin(doc, plan.ref, plan.delta);
    if (written)
        *written = out;
    return out.ok;
}

QString dragViolationName(const DrcViolation& v)
{
    if (v.check == QLatin1String("clearance")) {
        return QStringLiteral("clearance %1/%2 on layer %3: %4 mm < %5 mm%6")
            .arg(v.netA,
                 v.netB,
                 QString::number(v.layer),
                 QString::number(v.measured, 'f', 4),
                 QString::number(v.required, 'f', 4),
                 v.pair.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(v.pair));
    }
    return QStringLiteral("width %1 on layer %2: %3 mm %4 %5 mm (rule %6)")
        .arg(v.netA,
             QString::number(v.layer),
             QString::number(v.measured, 'f', 4),
             v.upper ? QStringLiteral(">") : QStringLiteral("<"),
             QString::number(v.upper ? v.limit : v.required, 'f', 4),
             v.rule);
}

DragOutcome performDrag(Document& doc, const DragPlan& plan, bool checkDrc)
{
    DragOutcome out;
    out.plan = plan;
    if (!plan.ok) {
        out.plan.error = plan.error.isEmpty() ? QStringLiteral("the plan is not valid") : plan.error;
        return out;
    }

    // The board's own design model, when it has one. Without it there is nothing
    // to compare against and the report says so instead of claiming a pass.
    NetClassSet classes;
    RuleLibrary lib;
    ClearanceMatrix matrix;
    if (checkDrc) {
        const QJsonObject design = doc.pcbDesign();
        if (!design.isEmpty()) {
            pcbDesignFromJson(design, classes, lib, matrix);
            out.hasDesign = true;
            out.violationsBefore = runDrc(doc, classes, lib, matrix).totalViolations();
        }
    }

    // PCB-UX2 — the guard needs the BEFORE island count, taken on the board as it
    // is, before anything is written. Only a stretch answers for a net: a part is
    // a translation (A3: its tracks are not stretched, and the report says so),
    // and a net-less drawing has nothing to keep joined.
    const bool stretch = plan.kind == DragKind::Endpoint || plan.kind == DragKind::Segment;
    if (stretch && !plan.net.isEmpty()) {
        const RatsnestReport before = computeRatsnest(doc, plan.net);
        out.join.ran = true;
        out.join.net = plan.net;
        out.join.islandsBefore = netIslands(before, plan.net);
        out.join.edgesBefore = netEdges(before, plan.net);
    }

    {
        TransactionScope tx(doc, QStringLiteral("PCBDRAG"));
        if (applyDrag(doc, plan, &out.plan)) {
            // PCB-UX2 — a stretch answers for the net it stretches. The copper
            // that cannot follow stays put, so the net is COUNTED after the write
            // and, if it now needs more connections than before, the move is
            // rolled back: a torn net is the friction this gesture exists to stop,
            // and half a gesture is worse than a refusal that names its reason.
            if (out.join.ran) {
                const RatsnestReport after = computeRatsnest(doc, out.join.net);
                out.join.islandsAfter = netIslands(after, out.join.net);
                out.join.edgesAfter = netEdges(after, out.join.net);
                if (out.join.islandsAfter > out.join.islandsBefore) {
                    out.join.refused = true;
                    out.plan.ok = false;
                    out.plan.error = joinRefusal(out, plan, plan.node);
                    tx.rollback();
                } else {
                    tx.commit();
                }
            } else {
                tx.commit();
            }
        } else {
            tx.rollback();
        }
    }
    if (!out.plan.ok)
        return out;

    if (out.hasDesign) {
        const DrcReport after = runDrc(doc, classes, lib, matrix);
        out.violationsAfter = after.totalViolations();
        for (const DrcViolation& v : after.violations)
            out.namedAfter << dragViolationName(v);
        out.notListedAfter = after.violationsNotListed;
    }
    return out;
}

} // namespace pcb
} // namespace viki
