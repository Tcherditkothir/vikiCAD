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

// Does the copper of `e` pass within `tol` of `p`? Pads and vias are the two
// shapes a route ends ON rather than in line with, so both the outline and the
// interior count: a track may land in the middle of a pad.
bool touches(const Entity& e, const Vec2d& p, double tol)
{
    if (const auto* c = dynamic_cast<const CircleEntity*>(&e)) {
        const double d = (p - c->center()).length();
        return d <= c->radius() + tol;
    }
    if (const auto* poly = dynamic_cast<const PolylineEntity*>(&e)) {
        const auto& vs = poly->vertices();
        if (vs.empty())
            return false;
        if (poly->isClosed() && roleOf(e) == QLatin1String("pad")) {
            std::vector<Vec2d> pts;
            pts.reserve(vs.size());
            for (const PolyVertex& v : vs)
                pts.push_back(v.pos);
            // Inside a closed pad outline (ray casting, the rule pcb::copperAt
            // uses for a pad click) counts as touching it.
            bool in = false;
            for (size_t i = 0, j = pts.size() - 1; i < pts.size(); j = i++) {
                if ((pts[i].y > p.y) != (pts[j].y > p.y)
                    && p.x < (pts[j].x - pts[i].x) * (p.y - pts[i].y)
                                     / (pts[j].y - pts[i].y)
                                 + pts[i].x)
                    in = !in;
            }
            if (in)
                return true;
        }
        const size_t n = vs.size();
        const size_t last = poly->isClosed() ? n : n - 1;
        for (size_t i = 0; i < last; ++i)
            if (distanceToSegment(p, vs[i].pos, vs[(i + 1) % n].pos) <= poly->width() / 2.0 + tol)
                return true;
        if (!poly->isClosed() && n == 1 && (vs[0].pos - p).length() <= tol)
            return true;
    }
    // Any other geometry (text, ellipse, region): its handles are the honest
    // answer to "is it here".
    for (const Vec2d& g : e.gripPoints())
        if ((g - p).length() <= tol)
            return true;
    return false;
}

// Every distinct id, in document draw order.
void addUnique(std::vector<EntityId>& ids, EntityId id)
{
    if (std::find(ids.begin(), ids.end(), id) == ids.end())
        ids.push_back(id);
}

QString describeAnchor(const Entity& e)
{
    const QString role = roleOf(e);
    QString label = role.isEmpty() ? QLatin1String(e.typeName()) : role;
    const QString pad = e.extra().value(QStringLiteral("pcb.pad")).toString();
    const QString comp = e.extra().value(QStringLiteral("pcb.comp")).toString();
    if (role == QLatin1String("pad") && !comp.isEmpty())
        return QStringLiteral("pad %1.%2").arg(comp, pad.isEmpty() ? QStringLiteral("?") : pad);
    return label;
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

DragTarget dragTargetAt(const Document& doc, const Vec2d& point, double tolerance)
{
    DragTarget t;
    const double tol = tolerance > 0.0 ? tolerance : 1e-3;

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
    const double tol = tolerance > 0.0 ? tolerance : 1e-3;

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
    // detach the route from it and no report would say so.
    std::vector<Vec2d> joints{seg->vertices()[0].pos, seg->vertices()[1].pos};
    std::vector<EntityId> followers;
    QStringList refusals;
    for (const Vec2d& joint : joints) {
        for (const EntityId id : doc.drawOrder()) {
            if (id == track)
                continue;
            const Entity* other = doc.entity(id);
            if (!other || netOf(*other) != plan.net)
                continue;
            const QString orole = roleOf(*other);
            const bool isTrack = orole == QLatin1String("track");
            // A pad or a via is a TERMINAL: it is on every layer, so the layer
            // test does not apply to it.
            const bool terminal = orole == QLatin1String("pad") || orole == QLatin1String("via");
            if (!terminal && layerOf(*other) != plan.layer)
                continue;
            if (isTrack) {
                if (const PolylineEntity* p = straightTrack(other)) {
                    const auto& vs = p->vertices();
                    if ((vs[0].pos - joint).length() <= tol
                        || (vs[1].pos - joint).length() <= tol) {
                        addUnique(followers, id);
                        continue;
                    }
                    continue;
                }
                // A track that is not TWO vertices cannot follow a bend.
                if (touches(*other, joint, tol))
                    refusals << QStringLiteral("%1 at (%2, %3) — it is not a straight track")
                                    .arg(describeAnchor(*other))
                                    .arg(joint.x, 0, 'f', 3)
                                    .arg(joint.y, 0, 'f', 3);
                continue;
            }
            // Arc / region / fill / pad / via of the same net.
            if (touches(*other, joint, tol))
                refusals << QStringLiteral("%1 at (%2, %3)")
                                .arg(describeAnchor(*other))
                                .arg(joint.x, 0, 'f', 3)
                                .arg(joint.y, 0, 'f', 3);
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
                if ((pos - joint).length() <= tol)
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

    // The SAME propagation rule as PCBTRACKMOVE: straight tracks, same net, same
    // layer, ending on the anchor. Anything of that net that lands here and
    // cannot follow is NAMED rather than silently left behind.
    std::vector<EntityId> ids;
    addUnique(ids, track);
    QStringList leftBehind;
    for (const EntityId id : doc.drawOrder()) {
        if (id == track)
            continue;
        const Entity* other = doc.entity(id);
        if (!other || netOf(*other) != plan.net)
            continue;
        const QString orole = roleOf(*other);
        const bool terminal = orole == QLatin1String("pad") || orole == QLatin1String("via");
        if (!terminal && layerOf(*other) != plan.layer)
            continue;
        if (const PolylineEntity* p = straightTrack(other)) {
            const auto& vs = p->vertices();
            if ((vs[0].pos - anchor).length() <= tol || (vs[1].pos - anchor).length() <= tol)
                addUnique(ids, id);
            continue;
        }
        if (orole == QLatin1String("pad") || orole == QLatin1String("via")
            || orole == QLatin1String("arc") || orole == QLatin1String("region")
            || orole == QLatin1String("fill")) {
            if (touches(*other, anchor, tol))
                leftBehind << describeAnchor(*other);
        }
    }
    for (const EntityId id : ids) {
        const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(id));
        if (!p)
            continue;
        DragItem item;
        item.id = id;
        for (const PolyVertex& v : p->vertices()) {
            item.polyline.push_back((v.pos - anchor).length() <= tol ? to : v.pos);
        }
        plan.items.push_back(item);
        plan.entities += 1;
    }
    plan.dragged = plan.entities - 1;
    plan.notes << QStringLiteral("the end moved; %1 neighbouring segment(s) of net %2 followed")
                      .arg(plan.dragged)
                      .arg(plan.net.isEmpty() ? QStringLiteral("(no net)") : plan.net);
    if (!leftBehind.isEmpty()) {
        plan.notes << QStringLiteral("left at the old node (they are anchors, not tracks): %1")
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

    {
        TransactionScope tx(doc, QStringLiteral("PCBDRAG"));
        if (applyDrag(doc, plan, &out.plan))
            tx.commit();
        else
            tx.rollback();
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
