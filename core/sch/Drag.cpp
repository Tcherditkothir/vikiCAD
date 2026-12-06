#include "sch/Drag.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>

#include <QJsonObject>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "geom/Xform2d.h"
#include "pcb/CrossSelect.h" // componentOfEntity / entitiesOfComponent (sch.comp aware)
#include "render/HitTest.h"
#include "sch/Geometry.h"
#include "sch/Netlist.h"

// GUI schéma: glisser un composant (ou un fil, un label) à la souris — the ONE
// rule, on the same contract as pcb/Drag.cpp. Read the header first: it states
// the two-function split (pure plan / apply in an OPEN transaction) and the
// rubber-band + refusal semantics.
namespace viki {
namespace sch {
namespace {

constexpr double kSamePoint = 1e-9;
// The netlist's own coincidence tolerance (sch/Geometry.h). A wire vertex
// "follows a pin" exactly when the netlist would have considered it ON the pin:
// one number, not two — the same rule core/edit/Arrange.cpp uses.
constexpr double kTol = kCoincidentTol;

QString roleOf(const Entity& e)
{
    return e.extra().value(QStringLiteral("sch.role")).toString();
}
bool coincident(const Vec2d& a, const Vec2d& b)
{
    return std::abs(a.x - b.x) <= kTol && std::abs(a.y - b.y) <= kTol;
}
bool nullDelta(const Vec2d& d)
{
    return std::abs(d.x) <= kTol && std::abs(d.y) <= kTol;
}
QString pointText(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

// The label/port entity's electrical anchor. An import or the wiring editor
// stores it in sch.connx/conny (and a port keeps a second candidate in
// connx2/conny2); a label with no tag anchors at its text position, which is
// the convention the netlist's gatherConductors applies (cands {0,0} → the
// reader falls back to the text's own position through the entity). We read the
// tag when present so a MOVED label keeps naming the node at its new place.
std::vector<Vec2d> anchorCandidates(const Entity& e, const Vec2d& textPos)
{
    std::vector<Vec2d> out;
    const QJsonObject& x = e.extra();
    if (x.contains(QStringLiteral("sch.connx")))
        out.push_back(Vec2d{x.value(QStringLiteral("sch.connx")).toDouble(),
                           x.value(QStringLiteral("sch.conny")).toDouble()});
    else
        out.push_back(textPos);
    if (x.contains(QStringLiteral("sch.connx2")))
        out.push_back(Vec2d{x.value(QStringLiteral("sch.connx2")).toDouble(),
                           x.value(QStringLiteral("sch.conny2")).toDouble()});
    return out;
}

Vec2d textPosition(const Entity* e)
{
    if (const auto* t = dynamic_cast<const TextEntity*>(e))
        return t->position();
    return Vec2d{};
}

// ------------------------------------------------------------- target at point
//
// Priority at the press: symbol > wire (segment) > wire end > label/port >
// junction. The click's own hit test (hittest::pickTopmost) is the arbiter for
// WHICH entity is under the pointer; this function then reads its sch.role and,
// for a symbol, resolves the whole part behind the pin/insert that was hit.
//
// A pin flattened out of a SYMBOL block has NO document entity — it lives in
// the block definition. The press therefore lands on the InsertEntity itself
// (pickTopmost expands it to the rendered geometry), or on one of the loose
// pin/wire/text entities of an IMPORTED sheet that carry sch.comp. Both resolve
// to a designator, and the part is the SET of entities carrying it.
SheetDragTarget targetFromEntity(const Document& doc, EntityId id, const Vec2d& point,
                                 double tol)
{
    SheetDragTarget t;
    const Entity* e = doc.entity(id);
    if (!e)
        return t;
    t.id = id;
    t.anchor = point;
    const QString role = roleOf(*e);
    t.role = role;
    t.net = e->extra().value(QStringLiteral("sch.net")).toString();

    // 1. A SYMBOL / imported component: dragging ANY of its entities (a pin,
    // the designator text, the body) drags the WHOLE part.
    const QString ref = pcb::componentOfEntity(doc, id);
    if (!ref.isEmpty() || dynamic_cast<const InsertEntity*>(e)) {
        QString designator = ref;
        if (designator.isEmpty())
            if (const auto* ins = dynamic_cast<const InsertEntity*>(e))
                designator = ins->attributes.value(QStringLiteral("DESIGNATOR")).toString();
        if (!designator.isEmpty()) {
            t.kind = SheetDragKind::Symbol;
            t.ref = designator;
            t.object = designator;
            // The anchor is the insert's own position (the part origin), not
            // the pressed pixel: the plan measures to - from, so keeping the
            // grab point is what preserves a sub-grid offset.
            return t;
        }
    }

    if (role == QLatin1String("wire")) {
        const auto* poly = dynamic_cast<const PolylineEntity*>(e);
        if (!poly || poly->vertices().size() < 2) {
            t.refusal = QStringLiteral("that wire is not a polyline: nothing to drag");
            return t;
        }
        // A press near a VERTEX is a wire-end drag; on the body it is the
        // segment. Distance to the vertex decides, with the same click tolerance.
        double best = 0.0;
        int bestIndex = -1;
        for (size_t i = 0; i < poly->vertices().size(); ++i) {
            const double d = (poly->vertices()[i].pos - point).length();
            if (bestIndex < 0 || d < best) {
                best = d;
                bestIndex = int(i);
            }
        }
        if (best <= tol && poly->vertices().size() >= 2) {
            t.kind = SheetDragKind::WireEnd;
            t.vertex = bestIndex;
            t.atStart = (bestIndex == 0);
            t.anchor = poly->vertices()[size_t(bestIndex)].pos;
            t.object = QStringLiteral("wire end %1").arg(pointText(t.anchor));
        } else {
            t.kind = SheetDragKind::Wire;
            t.object = QStringLiteral("wire %1").arg(qint64(id));
        }
        return t;
    }
    if (role == QLatin1String("netlabel") || role == QLatin1String("powerport")
        || role == QLatin1String("port")) {
        const auto* text = dynamic_cast<const TextEntity*>(e);
        t.kind = role == QLatin1String("port") ? SheetDragKind::Port : SheetDragKind::Label;
        t.object = text ? text->text().trimmed() : QStringLiteral("<%1>").arg(role);
        t.anchor = anchorCandidates(*e, textPosition(e)).front();
        return t;
    }
    if (role == QLatin1String("junction")) {
        if (const auto* circle = dynamic_cast<const CircleEntity*>(e)) {
            t.kind = SheetDragKind::Junction;
            t.object = QStringLiteral("junction %1").arg(pointText(circle->center()));
            t.anchor = circle->center();
            return t;
        }
    }
    t.refusal = QStringLiteral("a %1 is not something a sheet drag moves")
                    .arg(role.isEmpty() ? QLatin1String(e->typeName()) : role);
    return t;
}

// ------------------------------------------------------------- plan geometry
//
// Applies a set of "point moves" to a ConductorSet WITHOUT a document: every
// conductor point (wire vertex, pin tip, junction, anchor candidate) that sits
// on a source node follows that node's delta. This is the VIRTUAL state the pure
// plan signs, and the exact same list the release writes as SheetDragItems.
struct PointMove {
    Vec2d from;
    Vec2d delta;
};

// The tips of a symbol's pins, gathered from the (flattened) conductors. Those
// are the nodes a moved symbol carries; wire vertices sitting on them stretch.
std::vector<PointMove> symbolPinMoves(const Document& doc, const QString& ref,
                                       const Vec2d& delta)
{
    std::vector<PointMove> out;
    const ConductorSet set = gatherConductors(doc);
    for (const Conductor& c : set.conductors) {
        if (!c.pin || c.pts.size() < 2 || c.designator != ref)
            continue;
        out.push_back(PointMove{c.pts.back(), delta});
    }
    return out;
}

// Wire vertices at the grabbed wire's two ends (segment) or at ONE end
// (wire-end) are the nodes that move. Wire vertices of OTHER wires that sit on
// those nodes follow (rubber-band), exactly as a route bends on a board.
std::vector<PointMove> wireNodeMoves(const Document& doc, const SheetDragTarget& target,
                                      const Vec2d& delta)
{
    std::vector<PointMove> out;
    const Entity* e = doc.entity(target.id);
    const auto* poly = dynamic_cast<const PolylineEntity*>(e);
    if (!poly)
        return out;
    if (target.kind == SheetDragKind::WireEnd && target.vertex >= 0
        && target.vertex < int(poly->vertices().size())) {
        out.push_back(PointMove{poly->vertices()[size_t(target.vertex)].pos, delta});
    } else {
        out.push_back(PointMove{poly->vertices().front().pos, delta});
        out.push_back(PointMove{poly->vertices().back().pos, delta});
    }
    return out;
}

void applyPointMoves(ConductorSet& set, const std::vector<PointMove>& moves)
{
    for (Vec2d& j : set.junctions) {
        for (const PointMove& m : moves)
            if (coincident(j, m.from))
                j += m.delta;
    }
}

// Apply EXACTLY the plan's SheetDragItems to a VIRTUAL ConductorSet. This is
// the "preview == result" invariant made structural: the same item list the
// release writes is what the wiring verdict reads, so a plan can never be
// judged on a state the document would not actually be in.
//
// A flattened symbol pin is not a document entity, so for a SYMBOL the pin
// conductors of that designator are translated by the plan's delta (the pin set
// moves as a whole). Every other conductor is matched by its document entity id:
// polyline empty = translate every point; polyline set = replace the vertices.
// Anchors (labels/ports) and junctions carry no plan item: the grabbed one is
// matched by its connection node through `moves`, the others stay put.
void applyPlanToSet(ConductorSet& set, const std::vector<SheetDragItem>& items,
                    const Vec2d& delta, const QString& symbolRef,
                    const std::vector<PointMove>& moves)
{
    std::map<EntityId, const SheetDragItem*> byId;
    for (const SheetDragItem& item : items)
        byId[item.id] = &item;

    for (Conductor& c : set.conductors) {
        if (c.pin && !symbolRef.isEmpty() && c.designator == symbolRef) {
            for (Vec2d& p : c.pts)
                p += delta;
            continue;
        }
        const auto it = c.id == kInvalidEntityId ? byId.end() : byId.find(c.id);
        if (it == byId.end())
            continue;
        const SheetDragItem& item = *it->second;
        if (item.polyline.empty()) {
            for (Vec2d& p : c.pts)
                p += delta;
        } else if (item.polyline.size() == c.pts.size()) {
            for (size_t i = 0; i < c.pts.size(); ++i)
                c.pts[i] = item.polyline[i];
        }
    }
    // A junction that sits on a moved node follows it (a dot is a statement
    // about that node). A junction the plan itself grabbed is in `byId` too,
    // but a CircleEntity is not a conductor — the `moves` pass covers it.
    applyPointMoves(set, moves);
    // Anchors: the grabbed label/port's connection node is a point move; an
    // anchor of ANOTHER label that happened to sit on the same node does NOT
    // follow (only the grabbed entity moved). So match by the plan's grabbed id.
    for (Anchor& a : set.anchors) {
        for (Vec2d& cand : a.cands) {
            for (const PointMove& m : moves)
                if (coincident(cand, m.from))
                    cand += m.delta;
        }
    }
}

// Build the SheetDragItems from the plan: the grabbed entity (translated or
// with new vertices), then every OTHER wire whose vertices sit on a moved node
// (stretched, not detached). A symbol is one item: the whole entity set moves
// by ONE delta (its pins are flattened from the block, so no item per pin).
void buildItems(const Document& doc, const SheetDragTarget& target,
                const std::vector<PointMove>& moves, SheetDragPlan& plan)
{
    // A SYMBOL / LABEL / PORT / JUNCTION / whole WIRE is translated as a whole:
    // one item per owned entity, polyline empty. A WIRE END is different — only
    // ONE of its vertices moves, so it is an item with a REBUILT polyline.
    const bool endGesture = target.kind == SheetDragKind::WireEnd;
    std::vector<EntityId> grabbed; // entities translated as a whole
    if (target.kind == SheetDragKind::Symbol) {
        grabbed = pcb::entitiesOfComponent(doc, target.ref);
        // A template-placed SYMBOL (S3.1) is ONE InsertEntity with a DESIGNATOR
        // attribute; entitiesOfComponent reads sch.comp / pcb.comp only, so add
        // the insert itself by its attribute when it is not already in the set.
        for (const EntityId id : doc.drawOrder()) {
            const Entity* e = doc.entity(id);
            if (const auto* ins = dynamic_cast<const InsertEntity*>(e))
                if (ins->attributes.value(QStringLiteral("DESIGNATOR")).toString() == target.ref)
                    grabbed.push_back(id);
        }
        std::sort(grabbed.begin(), grabbed.end());
        grabbed.erase(std::unique(grabbed.begin(), grabbed.end()), grabbed.end());
    } else if (!endGesture) {
        grabbed.push_back(target.id);
    }
    for (const EntityId id : grabbed) {
        if (!doc.entity(id))
            continue;
        SheetDragItem item;
        item.id = id; // polyline empty = translate by plan.delta
        plan.items.push_back(item);
    }

    // The set of ids that already have an item (so a wire is never written
    // twice: once as grabbed, once as a follower).
    std::set<EntityId> haveItem;
    for (const SheetDragItem& item : plan.items)
        haveItem.insert(item.id);

    // Rubber-band: EVERY wire (the grabbed one included, for an END gesture)
    // with a vertex sitting on a moved node has that vertex stretched to the
    // node's new place. A pin tip is not a document entity — it belongs to the
    // symbol, which the grabbed set already translated.
    for (const EntityId id : doc.drawOrder()) {
        if (haveItem.count(id))
            continue;
        const Entity* e = doc.entity(id);
        if (!e || roleOf(*e) != QLatin1String("wire"))
            continue;
        const auto* poly = dynamic_cast<const PolylineEntity*>(e);
        if (!poly)
            continue;
        std::vector<Vec2d> verts;
        int moved = 0;
        for (const PolyVertex& v : poly->vertices()) {
            Vec2d p = v.pos;
            for (const PointMove& m : moves) {
                if (coincident(p, m.from)) {
                    p += m.delta;
                    ++moved;
                    break;
                }
            }
            verts.push_back(p);
        }
        if (moved > 0) {
            SheetDragItem item;
            item.id = id;
            item.polyline = std::move(verts);
            plan.items.push_back(item);
            plan.followed += 1;
        }
    }
    plan.entities = int(plan.items.size());
}

// One line per net: its pins, sorted, as a stable group identity. A net's NAME
// is deliberately OMITTED for auto nets (auto names are assigned by draw order,
// so they shift when geometry moves without any wiring change); a NAMED net
// keeps its name in the key so a pin dropped onto "GND" is a visible change.
std::map<QString, QString> pinGroups(const Netlist& nl)
{
    std::map<QString, QString> out;
    for (const NetEntry& net : nl.nets) {
        QStringList members;
        for (const NetPin& p : net.pins)
            members << QStringLiteral("%1/%2").arg(p.designator, p.pin);
        members.sort();
        const QString group = members.join(QLatin1Char(' '));
        const bool named = net.kind != QLatin1String("auto") && !net.name.isEmpty();
        const QString key = named ? QStringLiteral("%1|%2|%3").arg(net.kind, net.name, group)
                                  : QStringLiteral("auto|%1").arg(group);
        for (const QString& m : members)
            out[m] = key;
    }
    for (const OrphanPin& o : nl.orphans)
        out[QStringLiteral("%1/%2").arg(o.designator, o.pin)] = QStringLiteral("orphan");
    return out;
}

// The SAME plan, applied to a VIRTUAL ConductorSet, then signed by the netlist
// builder. No document is touched. The signature compares the pin GROUPS (which
// pins share a node), never the auto "NetC<n>" names: moving a part with its
// wires keeps every group identical; dropping a pin onto another net's wire
// merges two groups, and that is a named refusal.
void judgeWiring(const Document& doc, const std::vector<PointMove>& moves,
                 SheetDragPlan& plan)
{
    const Netlist before = buildNetlist(doc); // the sheet as it IS
    ConductorSet after = gatherConductors(doc); // the VIRTUAL after state
    const QString symbolRef =
        plan.kind == SheetDragKind::Symbol ? plan.ref : QString();
    // The verdict reads the SAME item list the release will write. A symbol's
    // flattened pins are translated with the part (they have no entity id); a
    // label's anchor follows its own delta through `moves`.
    applyPlanToSet(after, plan.items, plan.delta, symbolRef, moves);
    const Netlist afterNl = netlistFromSet(after);

    plan.signatureBefore = structuralSignature(before);
    plan.signatureAfter = structuralSignature(afterNl);
    plan.wiringChecked = true;
    if (plan.signatureBefore == plan.signatureAfter) {
        plan.ok = true; // the plan is valid: the release will write these items
        return;
    }

    plan.wiringRefused = true;
    plan.ok = false;
    // Name the pins whose GROUP changed. Groups are keyed by sorted member
    // lists, so the auto names never enter the comparison.
    const std::map<QString, QString> groupBefore = pinGroups(before);
    const std::map<QString, QString> groupAfter = pinGroups(afterNl);
    for (const auto& kv : groupBefore) {
        const auto it = groupAfter.find(kv.first);
        if (it == groupAfter.end() || it->second != kv.second)
            plan.changedPins << QStringLiteral("%1: '%2' → '%3'")
                                   .arg(kv.first, kv.second,
                                        it == groupAfter.end()
                                            ? QStringLiteral("(pin left its net)")
                                            : it->second);
    }
    for (const auto& kv : groupAfter)
        if (groupBefore.find(kv.first) == groupBefore.end())
            plan.changedPins << QStringLiteral("%1: a new pin on '%2'")
                                   .arg(kv.first, kv.second);
    plan.error = QStringLiteral(
                     "refused: this drag would CHANGE the wiring — a pin would fall on "
                     "another net (or a connection would be lost). Nothing was written: "
                     "%1 pin(s) would change node, named below. Move the anchor, or drag "
                     "the wire end instead")
                     .arg(plan.changedPins.size());
    plan.items.clear();
    plan.entities = 0;
    plan.followed = 0;
}

} // namespace

const char* sheetDragKindName(SheetDragKind kind)
{
    switch (kind) {
    case SheetDragKind::Symbol:
        return "symbol";
    case SheetDragKind::Wire:
        return "wire";
    case SheetDragKind::WireEnd:
        return "wire-end";
    case SheetDragKind::Label:
        return "label";
    case SheetDragKind::Port:
        return "port";
    case SheetDragKind::Junction:
        return "junction";
    case SheetDragKind::None:
        break;
    }
    return "none";
}

QString structuralSignature(const Netlist& nl)
{
    QStringList lines;
    for (const NetEntry& net : nl.nets) {
        QStringList members;
        for (const NetPin& p : net.pins)
            members << QStringLiteral("%1/%2").arg(p.designator, p.pin);
        members.sort();
        if (members.isEmpty() && net.name.isEmpty())
            continue;
        // Only the GROUP (sorted pins) and, for a NAMED net, its name. Auto nets
        // are "NetC<n>" by draw order: including that name would make a pure
        // translation look like a wiring change (a false refusal). A pin dropped
        // onto GND changes the group of a NAMED net, and that IS a change.
        if (net.kind != QLatin1String("auto") && !net.name.isEmpty())
            lines << QStringLiteral("%1|%2|%3")
                         .arg(net.kind, net.name, members.join(QLatin1Char(' ')));
        else
            lines << QStringLiteral("auto|%1").arg(members.join(QLatin1Char(' ')));
    }
    for (const OrphanPin& o : nl.orphans)
        lines << QStringLiteral("orphan|%1/%2").arg(o.designator, o.pin);
    lines.sort();
    return lines.join(QLatin1Char('\n'));
}

SheetDragTarget sheetDragTargetAt(const Document& doc, const Vec2d& point, double tolerance)
{
    const double tol = tolerance > 0.0 ? tolerance : 1e-3;
    // The CARD's priority at the press, not the renderer's pick order:
    //   symbol (with its pins) > wire (segment) > wire end > label/port > junction.
    // pickStack gives EVERY candidate within reach (nearest first on a sheet),
    // so a symbol pin drawn under a wire, or a label text drawn over a pin, can
    // both be considered instead of whichever stroke the painter put on top.
    // The first candidate whose CLASS wins the priority is the gesture's target.
    const std::vector<hittest::PickHit> stack = hittest::pickStack(doc, point, tol);
    if (stack.empty())
        return {};

    // Class rank, lower = higher priority.
    auto classRank = [](const SheetDragTarget& t) {
        switch (t.kind) {
        case SheetDragKind::Symbol:
            return 0;
        case SheetDragKind::Wire:
            return 1;
        case SheetDragKind::WireEnd:
            return 2;
        case SheetDragKind::Label:
        case SheetDragKind::Port:
            return 3;
        case SheetDragKind::Junction:
            return 4;
        case SheetDragKind::None:
            break;
        }
        return 9;
    };

    // Point-like electrical targets (a label's anchor, a junction dot) are
    // small: a stroke-based pick can miss the text glyph or the circle rim while
    // the eye is right on it. Add them as candidates by their CONNECTION point /
    // centre, so the card's priority is about the OBJECT, not about which
    // primitive the renderer happened to draw on top.
    std::vector<SheetDragTarget> candidates;
    for (const hittest::PickHit& hit : stack)
        candidates.push_back(targetFromEntity(doc, hit.id, point, tol));
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString role = roleOf(*e);
        bool add = false;
        Vec2d here;
        if (role == QLatin1String("junction")) {
            if (const auto* circle = dynamic_cast<const CircleEntity*>(e)) {
                here = circle->center();
                add = (here - point).length() <= tol;
            }
        } else if (role == QLatin1String("netlabel")
                   || role == QLatin1String("powerport")
                   || role == QLatin1String("port")) {
            here = anchorCandidates(*e, textPosition(e)).front();
            add = (here - point).length() <= tol
                  || doc.entityBounds(*e).inflated(tol).contains(point);
        }
        if (add)
            candidates.push_back(targetFromEntity(doc, id, point, tol));
    }

    SheetDragTarget best;
    int bestRank = 9;
    double bestDistance = 0.0;
    for (SheetDragTarget& t : candidates) {
        const int rank = classRank(t);
        if (rank >= 9 || t.kind == SheetDragKind::None)
            continue;
        // A symbol that owns the pin under the cursor wins even when the pick
        // stack put a loose wire first; within one class, the nearest wins.
        const double d = (t.anchor - point).length();
        if (rank < bestRank || (rank == bestRank && d < bestDistance - 1e-9)) {
            best = t;
            bestRank = rank;
            bestDistance = d;
        }
    }
    if (best.kind == SheetDragKind::None && !stack.empty()) {
        // There WAS something under the pointer but it is not draggable: name
        // the reason from the first candidate instead of a silent "nothing".
        best = targetFromEntity(doc, stack.front().id, point, tol);
    }
    return best;
}

SheetDragPlan planSheetDrag(const Document& doc, const SheetDragTarget& target,
                           const Vec2d& from, const Vec2d& to)
{
    SheetDragPlan plan;
    plan.kind = target.kind;
    plan.object = target.object;
    plan.ref = target.ref;
    plan.net = target.net;
    plan.from = from;
    plan.to = to;
    plan.delta = to - from;
    if (target.kind == SheetDragKind::None) {
        plan.error = target.refusal.isEmpty() ? QStringLiteral("nothing to drag here")
                                              : target.refusal;
        return plan;
    }
    if (nullDelta(plan.delta)) {
        plan.error = QStringLiteral("the two points are the same: that is a click, not a drag");
        return plan;
    }

    std::vector<PointMove> moves;
    switch (target.kind) {
    case SheetDragKind::Symbol:
        moves = symbolPinMoves(doc, target.ref, plan.delta);
        break;
    case SheetDragKind::Wire:
    case SheetDragKind::WireEnd:
        moves = wireNodeMoves(doc, target, plan.delta);
        break;
    case SheetDragKind::Label:
    case SheetDragKind::Port:
    case SheetDragKind::Junction:
        // A label/port/junction moves as a whole; its connection node goes with
        // it (the anchor tag is shifted by applySheetDrag). No other conductor
        // follows: a label names the node at its anchor, it is not a wire.
        moves.push_back(PointMove{target.anchor, plan.delta});
        break;
    case SheetDragKind::None:
        break;
    }

    buildItems(doc, target, moves, plan);
    if (plan.entities == 0) {
        plan.error = QStringLiteral("nothing to move: '%1' owns no entity on this sheet")
                         .arg(target.object);
        return plan;
    }

    // The named verdict, PURE: the virtual set is signed by the netlist. A drag
    // that changes no connection is written; a drag that would put a pin on
    // another net is refused with the pins and the nets named.
    judgeWiring(doc, moves, plan);
    if (!plan.ok)
        return plan;

    plan.ok = true;
    plan.signature = QStringLiteral("%1 net group(s) · identical before and after")
                         .arg(plan.signatureBefore.isEmpty()
                                  ? 0
                                  : plan.signatureBefore.count(QLatin1Char('\n')) + 1);
    if (plan.followed > 0)
        plan.notes << QStringLiteral("%1 wire(s) followed the node (rubber-band: the wire "
                                     "stretches, it does not detach)")
                          .arg(plan.followed);
    plan.notes << QStringLiteral("%1 entit(ies) move together: one delta, one undo")
                     .arg(plan.entities);
    return plan;
}

bool applySheetDrag(Document& doc, const SheetDragPlan& plan, SheetDragPlan* written)
{
    SheetDragPlan out = plan;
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
    // Check the whole plan BEFORE writing anything: a half-applied plan is worse
    // than a drag that did not happen.
    for (const SheetDragItem& item : plan.items) {
        const Entity* e = doc.entity(item.id);
        if (!e) {
            out.error = QStringLiteral("entity %1 of the plan no longer exists")
                            .arg(qint64(item.id));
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
    for (const SheetDragItem& item : plan.items) {
        Entity* e = doc.beginModify(item.id);
        if (!e) {
            doc.endModify(item.id);
            continue;
        }
        if (item.polyline.empty()) {
            e->transform(Xform2d::translation(plan.delta));
        } else if (auto* poly = dynamic_cast<PolylineEntity*>(e)) {
            std::vector<PolyVertex> verts = poly->vertices();
            for (size_t i = 0; i < verts.size(); ++i)
                verts[i].pos = item.polyline[i];
            poly->setVertices(std::move(verts));
        }
        // A label / port / junction names its node through sch.connx/conny (and
        // a port keeps a second candidate). The tag is NOT a geometry field, so
        // a plain transform would leave the netlist naming the OLD node. Shift
        // it by the same delta INSIDE this transaction: one undo restores all.
        QJsonObject x = e->extra();
        bool tagMoved = false;
        for (const QString& kx : {QStringLiteral("sch.connx"), QStringLiteral("sch.connx2")}) {
            if (!x.contains(kx))
                continue;
            const QString ky = kx == QStringLiteral("sch.connx")
                                   ? QStringLiteral("sch.conny")
                                   : QStringLiteral("sch.conny2");
            x[kx] = x.value(kx).toDouble() + plan.delta.x;
            x[ky] = x.value(ky).toDouble() + plan.delta.y;
            tagMoved = true;
        }
        if (tagMoved)
            e->setExtra(x);
        doc.endModify(item.id);
        changed += 1;
    }
    out.ok = changed > 0;
    out.entities = changed;
    if (!out.ok)
        out.error = QStringLiteral("nothing was moved");
    if (written)
        *written = out;
    return out.ok;
}

SheetDragPlan performSheetDrag(Document& doc, const SheetDragTarget& target,
                               const Vec2d& from, const Vec2d& to)
{
    SheetDragPlan plan = planSheetDrag(doc, target, from, to);
    if (!plan.ok)
        return plan;
    SheetDragPlan written;
    {
        TransactionScope tx(doc, QStringLiteral("SCHDRAG"));
        if (applySheetDrag(doc, plan, &written))
            tx.commit();
        else
            tx.rollback();
    }
    return written.ok ? written : plan;
}

} // namespace sch
} // namespace viki
