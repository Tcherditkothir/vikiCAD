#include "edit/Arrange.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <QHash>

#include "doc/Block.h"
#include "doc/EntitiesEx.h"
#include "sch/Geometry.h"
#include "sch/Netlist.h"

// M2 (PCB-B3) — the implementation of ALIGN / DISTRIBUTE. Read Arrange.h first:
// it states the contract (one transaction, the wiring PROVED unchanged or the
// refusal names the pins that would have changed net).
namespace viki {
namespace arrange {
namespace {

// The netlist's own coincidence tolerance (sch::kCoincidentTol). A vertex
// "follows a pin" exactly when the netlist would have considered it ON the pin:
// one number, not two.
constexpr double kTol = 1e-6;

bool coincident(const Vec2d& a, const Vec2d& b)
{
    return std::abs(a.x - b.x) <= kTol && std::abs(a.y - b.y) <= kTol;
}

bool sameDelta(const Vec2d& a, const Vec2d& b)
{
    return coincident(a, b);
}

bool nullDelta(const Vec2d& d)
{
    return std::abs(d.x) <= kTol && std::abs(d.y) <= kTol;
}

QString pointText(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

QString boxText(const BBox2d& b)
{
    if (!b.isValid())
        return QStringLiteral("(no geometry)");
    return QStringLiteral("(%1,%2)-(%3,%4)")
        .arg(b.min.x, 0, 'f', 3)
        .arg(b.min.y, 0, 'f', 3)
        .arg(b.max.x, 0, 'f', 3)
        .arg(b.max.y, 0, 'f', 3);
}

// ------------------------------------------------------------ item resolution

// The component an entity belongs to, by the tags the importers write:
// `sch.comp` on a sheet, `pcb.comp` on a board, and — for a symbol placed with
// SYMBOL (S3.1), which is ONE InsertEntity of a block — the insert's DESIGNATOR
// attribute. Empty = the entity stands for no component.
QString componentKeyOf(const Document& doc, EntityId id)
{
    const Entity* e = doc.entity(id);
    if (!e)
        return QString();
    const QJsonObject& x = e->extra();
    QString key = x.value(QStringLiteral("sch.comp")).toString();
    if (key.isEmpty())
        key = x.value(QStringLiteral("pcb.comp")).toString();
    if (!key.isEmpty())
        return key;
    if (const auto* ins = dynamic_cast<const InsertEntity*>(e))
        return ins->attributes.value(QStringLiteral("DESIGNATOR")).toString();
    return QString();
}

BBox2d boundsOf(const Document& doc, const std::vector<EntityId>& ids)
{
    BBox2d box;
    for (const EntityId id : ids) {
        const Entity* e = doc.entity(id);
        if (e)
            box.expand(doc.entityBounds(*e));
    }
    return box;
}

Item makeItem(const Document& doc, const QString& name, std::vector<EntityId> ids)
{
    Item it;
    it.name = name;
    it.entities = std::move(ids);
    it.bounds = boundsOf(doc, it.entities);
    return it;
}

double edgeValue(AlignEdge edge, const BBox2d& b)
{
    switch (edge) {
    case AlignEdge::Left:
        return b.min.x;
    case AlignEdge::Right:
        return b.max.x;
    case AlignEdge::Top:
        return b.max.y; // Y is up: TOP is the greater Y
    case AlignEdge::Bottom:
        return b.min.y;
    case AlignEdge::CenterH:
        return b.center().x;
    case AlignEdge::CenterV:
        return b.center().y;
    }
    return b.min.x;
}

bool alignsAlongX(AlignEdge edge)
{
    return edge == AlignEdge::Left || edge == AlignEdge::Right || edge == AlignEdge::CenterH;
}

// ------------------------------------------------------------------- the plan

// The vertices of a wire that sit exactly on the tip of a pin of a moved
// component FOLLOW that component: the wire stretches instead of detaching.
// Everything that cannot follow is named in `notes`, and the electrical check in
// applyPlan() is what decides whether the result is acceptable — the plan never
// claims the wiring survived.
void planWiring(const Document& doc, Plan& plan)
{
    if (plan.moves.empty())
        return;
    QHash<QString, Vec2d> deltaOf;
    for (const Move& m : plan.moves)
        deltaOf.insert(m.name, m.delta);
    if (deltaOf.isEmpty())
        return;

    const sch::ConductorSet set = sch::gatherConductors(doc);

    struct Tip {
        QString ref;
        QString pin;
        Vec2d p;
    };
    std::vector<Tip> tips;
    for (const sch::Conductor& c : set.conductors) {
        if (!c.pin || c.pts.size() < 2)
            continue;
        if (c.designator.isEmpty())
            continue;
        Tip t;
        t.ref = c.designator;
        t.pin = c.pinnumber;
        t.p = c.pts.back();
        tips.push_back(t);
    }
    if (tips.empty())
        return;

    for (const sch::Conductor& c : set.conductors) {
        if (c.pin)
            continue;
        const auto* poly = dynamic_cast<const PolylineEntity*>(doc.entity(c.id));
        if (!poly)
            continue;
        std::vector<PolyVertex> verts = poly->vertices();
        int moved = 0;
        for (PolyVertex& v : verts) {
            std::vector<Vec2d> deltas;
            QStringList stay;
            for (const Tip& t : tips) {
                if (!coincident(t.p, v.pos))
                    continue;
                const auto it = deltaOf.constFind(t.ref);
                if (it == deltaOf.constEnd()) {
                    stay << QStringLiteral("%1/%2").arg(t.ref, t.pin);
                    continue;
                }
                deltas.push_back(it.value());
            }
            if (deltas.empty())
                continue;
            if (!stay.isEmpty()) {
                // A node shared with a part that stays: the vertex cannot follow
                // both, so it follows nobody. The electrical check below is what
                // says whether that breaks a net.
                plan.notes << QStringLiteral(
                                  "wire %1: the vertex %2 is also the pin tip of %3, which is "
                                  "not moving — the vertex was left in place")
                                  .arg(c.id)
                                  .arg(pointText(v.pos), stay.join(QStringLiteral(" ")));
                continue;
            }
            bool allSame = true;
            for (const Vec2d& d : deltas)
                if (!sameDelta(d, deltas.front()))
                    allSame = false;
            if (!allSame) {
                plan.notes << QStringLiteral(
                                  "wire %1: the vertex %2 is shared by pins moving by different "
                                  "deltas — the vertex was left in place")
                                  .arg(c.id)
                                  .arg(pointText(v.pos));
                continue;
            }
            v.pos += deltas.front();
            ++moved;
        }
        if (moved > 0) {
            WireFollow f;
            f.id = c.id;
            f.moved = moved;
            f.vertices.reserve(verts.size());
            for (const PolyVertex& v : verts)
                f.vertices.push_back(v.pos);
            plan.wires.push_back(f);
        }
    }
}

// ----------------------------------------------------------------- l'écriture

std::map<QString, QString> signatureMap(const std::vector<PinNet>& sig)
{
    std::map<QString, QString> m;
    for (const PinNet& p : sig)
        m[p.key] = p.net;
    return m;
}

} // namespace

// --------------------------------------------------------------------- noms

QString alignEdgeName(AlignEdge edge)
{
    switch (edge) {
    case AlignEdge::Left:
        return QStringLiteral("left");
    case AlignEdge::Right:
        return QStringLiteral("right");
    case AlignEdge::Top:
        return QStringLiteral("top");
    case AlignEdge::Bottom:
        return QStringLiteral("bottom");
    case AlignEdge::CenterH:
        return QStringLiteral("center-h");
    case AlignEdge::CenterV:
        return QStringLiteral("center-v");
    }
    return QStringLiteral("left");
}

bool alignEdgeFromName(const QString& text, AlignEdge* out)
{
    const QString t = text.trimmed().toLower();
    const AlignEdge values[] = {AlignEdge::Left,  AlignEdge::Right,   AlignEdge::Top,
                                AlignEdge::Bottom, AlignEdge::CenterH, AlignEdge::CenterV};
    for (const AlignEdge e : values)
        if (alignEdgeName(e) == t) {
            if (out)
                *out = e;
            return true;
        }
    // The spellings a hand writes: CENTER / CENTRE (with an optional H/V tail).
    if (t == QLatin1String("center") || t == QLatin1String("centre")
        || t == QLatin1String("centre-h")) {
        if (out)
            *out = AlignEdge::CenterH;
        return true;
    }
    if (t == QLatin1String("centre-v")) {
        if (out)
            *out = AlignEdge::CenterV;
        return true;
    }
    return false;
}

QString distributeBasisName(DistributeBasis basis)
{
    return basis == DistributeBasis::Centers ? QStringLiteral("centers")
                                             : QStringLiteral("edges");
}

// ------------------------------------------------------------------- items

ItemSet itemsFromSelection(const Document& doc, const std::vector<EntityId>& ids)
{
    ItemSet out;
    if (ids.empty()) {
        out.error = QStringLiteral(
            "the selection is empty — select the components to arrange first (SELECT, or a "
            "selection made on the canvas)");
        return out;
    }

    QStringList componentOrder;
    std::vector<EntityId> anonymous;
    for (const EntityId id : ids) {
        const QString key = componentKeyOf(doc, id);
        if (key.isEmpty()) {
            anonymous.push_back(id);
            continue;
        }
        if (!componentOrder.contains(key))
            componentOrder << key;
    }

    for (const QString& key : componentOrder) {
        std::vector<EntityId> owned;
        for (const EntityId id : doc.drawOrder())
            if (componentKeyOf(doc, id) == key)
                owned.push_back(id);
        Item it = makeItem(doc, key, std::move(owned));
        if (!it.bounds.isValid())
            out.notes << QStringLiteral("%1 names no geometry — it cannot be aligned").arg(key);
        else
            out.items.push_back(std::move(it));
    }
    for (const EntityId id : anonymous) {
        Item it = makeItem(doc, QStringLiteral("object %1").arg(id), {id});
        if (!it.bounds.isValid()) {
            out.notes << QStringLiteral("object %1 has no bounds — skipped").arg(id);
            continue;
        }
        out.items.push_back(std::move(it));
    }

    if (out.items.size() < 2) {
        out.error = QStringLiteral(
                        "the selection resolves to %1 movable thing(s) — an arrangement needs at "
                        "least two (the selection held %2 entity(ies))")
                        .arg(out.items.size())
                        .arg(ids.size());
        return out;
    }
    out.notes << QStringLiteral("%1 entity(ies) → %2 item(s): %3")
                     .arg(ids.size())
                     .arg(out.items.size())
                     .arg([&out] {
                         QStringList names;
                         for (const Item& it : out.items)
                             names << it.name;
                         return names.join(QStringLiteral(" "));
                     }());
    out.ok = true;
    return out;
}

ItemSet itemsOfComponents(const Document& doc, const QStringList& refs)
{
    ItemSet out;
    if (refs.isEmpty()) {
        out.error = QStringLiteral(
            "the cross-selection is empty — build it with SELECTPCB / SELECTSCH, or select the "
            "components on the canvas");
        return out;
    }
    QStringList seen;
    for (const QString& ref : refs) {
        if (seen.contains(ref))
            continue;
        seen << ref;
        std::vector<EntityId> owned;
        for (const EntityId id : doc.drawOrder())
            if (componentKeyOf(doc, id) == ref)
                owned.push_back(id);
        if (owned.empty()) {
            out.error = QStringLiteral(
                            "'%1' is named in the selection but this document draws no component "
                            "of that designator (sch.comp / pcb.comp / an insert DESIGNATOR)")
                            .arg(ref);
            return out;
        }
        Item it = makeItem(doc, ref, std::move(owned));
        if (!it.bounds.isValid()) {
            out.error = QStringLiteral("'%1' has no geometry — it cannot be aligned").arg(ref);
            return out;
        }
        out.items.push_back(std::move(it));
    }
    if (out.items.size() < 2) {
        out.error = QStringLiteral("only %1 component named — an arrangement needs at least two")
                        .arg(out.items.size());
        return out;
    }
    out.ok = true;
    return out;
}

// ------------------------------------------------------------------- plans

Plan planAlign(const Document& doc, const std::vector<Item>& items, AlignEdge edge)
{
    Plan plan;
    plan.edge = edge;
    plan.name = QStringLiteral("ALIGN %1").arg(alignEdgeName(edge).toUpper());

    if (items.size() < 2) {
        plan.ok = false;
        plan.error = QStringLiteral("ALIGN %1 needs at least two items (got %2)")
                         .arg(alignEdgeName(edge).toUpper())
                         .arg(items.size());
        return plan;
    }
    for (const Item& it : items) {
        if (!it.bounds.isValid()) {
            plan.ok = false;
            plan.error = QStringLiteral("'%1' has no geometry to align").arg(it.name);
            return plan;
        }
    }

    const bool alongX = alignsAlongX(edge);
    // The reference is the EXTREME item in the aligning direction (Altium's rule
    // and the only one a draughtsman can predict): the LEFT-most left edge for
    // LEFT, the TOP-most top edge for TOP. The two CENTRE modes have no extreme:
    // they use the centre of the selection's own bounding box, which is stated in
    // the report.
    BBox2d all;
    for (const Item& it : items)
        all.expand(it.bounds);

    double target = 0.0;
    switch (edge) {
    case AlignEdge::Left:
        target = std::min_element(items.begin(), items.end(), [](const Item& a, const Item& b) {
                     return a.bounds.min.x < b.bounds.min.x;
                 })->bounds.min.x;
        break;
    case AlignEdge::Right:
        target = std::max_element(items.begin(), items.end(), [](const Item& a, const Item& b) {
                     return a.bounds.max.x < b.bounds.max.x;
                 })->bounds.max.x;
        break;
    case AlignEdge::Top:
        target = std::max_element(items.begin(), items.end(), [](const Item& a, const Item& b) {
                     return a.bounds.max.y < b.bounds.max.y;
                 })->bounds.max.y;
        break;
    case AlignEdge::Bottom:
        target = std::min_element(items.begin(), items.end(), [](const Item& a, const Item& b) {
                     return a.bounds.min.y < b.bounds.min.y;
                 })->bounds.min.y;
        break;
    case AlignEdge::CenterH:
        target = all.center().x;
        break;
    case AlignEdge::CenterV:
        target = all.center().y;
        break;
    }

    for (const Item& it : items) {
        const double current = edgeValue(edge, it.bounds);
        const double d = target - current;
        Move m;
        m.name = it.name;
        m.entities = it.entities;
        m.before = it.bounds;
        m.aligned = target;
        m.delta = alongX ? Vec2d{d, 0.0} : Vec2d{0.0, d};
        if (!nullDelta(m.delta))
            plan.moves.push_back(std::move(m));
    }

    if (alongX)
        plan.lineFrom = plan.lineTo = Vec2d{target, all.min.y - 1.0};
    else
        plan.lineFrom = plan.lineTo = Vec2d{all.min.x - 1.0, target};
    if (alongX)
        plan.lineTo.y = all.max.y + 1.0;
    else
        plan.lineTo.x = all.max.x + 1.0;
    plan.hasGuide = true;

    plan.notes << QStringLiteral("aligned on %1 · reference %2 mm (the %3 item)")
                      .arg(alignEdgeName(edge))
                      .arg(target, 0, 'f', 3)
                      .arg(edge == AlignEdge::CenterH || edge == AlignEdge::CenterV
                               ? QStringLiteral("selection's centre")
                               : QStringLiteral("extreme"));
    planWiring(doc, plan);
    return plan;
}

Plan planDistribute(const Document& doc, const std::vector<Item>& items,
                    DistributeAxis axis, DistributeBasis basis, double gap)
{
    Plan plan;
    plan.edge = axis == DistributeAxis::Horizontal ? AlignEdge::CenterH : AlignEdge::CenterV;
    plan.name = QStringLiteral("DISTRIBUTE %1").arg(axis == DistributeAxis::Horizontal
                                                        ? QStringLiteral("H")
                                                        : QStringLiteral("V"));

    if (items.size() < 3) {
        plan.ok = false;
        plan.error = QStringLiteral(
                        "DISTRIBUTE needs at least three items (two extremes and something "
                        "between them) — got %1")
                        .arg(items.size());
        return plan;
    }
    for (const Item& it : items) {
        if (!it.bounds.isValid()) {
            plan.ok = false;
            plan.error = QStringLiteral("'%1' has no geometry to distribute").arg(it.name);
            return plan;
        }
    }

    const bool alongX = axis == DistributeAxis::Horizontal;
    auto centreOf = [alongX](const BBox2d& b) { return alongX ? b.center().x : b.center().y; };
    auto minOf = [alongX](const BBox2d& b) { return alongX ? b.min.x : b.min.y; };
    auto maxOf = [alongX](const BBox2d& b) { return alongX ? b.max.x : b.max.y; };
    auto widthOf = [alongX](const BBox2d& b) { return alongX ? b.width() : b.height(); };

    // Ordered along the axis by CENTRE: the extremes are what stays put, and the
    // order is the geometric one (not the selection order — distributing in
    // selection order would let two crossed items swap places).
    std::vector<const Item*> ordered;
    ordered.reserve(items.size());
    for (const Item& it : items)
        ordered.push_back(&it);
    std::stable_sort(ordered.begin(), ordered.end(),
                     [&centreOf](const Item* a, const Item* b) {
                         return centreOf(a->bounds) < centreOf(b->bounds);
                     });

    std::vector<double> deltas(items.size(), 0.0);
    QStringList notes;

    if (basis == DistributeBasis::Centers) {
        const double c0 = centreOf(ordered.front()->bounds);
        const double c1 = centreOf(ordered.back()->bounds);
        const double step = (c1 - c0) / double(ordered.size() - 1);
        for (size_t i = 0; i < ordered.size(); ++i)
            deltas[i] = (c0 + step * double(i)) - centreOf(ordered[i]->bounds);
        notes << QStringLiteral("equal spacing between CENTRES: %1 mm, %2 items, extremes fixed")
                     .arg(step, 0, 'f', 3)
                     .arg(ordered.size());
    } else {
        // EDGES: equal clearance between the bodies. From the two extremes unless a
        // GAP is given explicitly — in which case the first item is the anchor and
        // the last one lands where the spacing puts it, which the report says.
        const double first = minOf(ordered.front()->bounds);
        double total = 0.0;
        for (const Item* it : ordered)
            total += widthOf(it->bounds);
        const double clearance =
            gap > 0.0 ? gap
                      : (maxOf(ordered.back()->bounds) - first - total) / double(ordered.size() - 1);
        double cursor = first;
        for (size_t i = 0; i < ordered.size(); ++i) {
            deltas[i] = cursor - minOf(ordered[i]->bounds);
            cursor += widthOf(ordered[i]->bounds) + clearance;
        }
        if (gap > 0.0)
            notes << QStringLiteral("equal clearance between EDGES: %1 mm (given), anchored on "
                                    "the first item")
                         .arg(clearance, 0, 'f', 3);
        else
            notes << QStringLiteral("equal clearance between EDGES: %1 mm (derived from the two "
                                    "extremes, which stay fixed)")
                         .arg(clearance, 0, 'f', 3);
        if (clearance < 0.0)
            plan.notes << QStringLiteral(
                "the bodies overlap by %1 mm: there is no room to spread them between the "
                "extremes — the result is still equal, but negative")
                              .arg(-clearance, 0, 'f', 3);
    }

    for (size_t i = 0; i < ordered.size(); ++i) {
        const Item* it = ordered[i];
        Move m;
        m.name = it->name;
        m.entities = it->entities;
        m.before = it->bounds;
        m.delta = alongX ? Vec2d{deltas[i], 0.0} : Vec2d{0.0, deltas[i]};
        m.aligned = centreOf(it->bounds) + deltas[i];
        if (!nullDelta(m.delta))
            plan.moves.push_back(std::move(m));
    }

    const BBox2d all = [&items] {
        BBox2d b;
        for (const Item& it : items)
            b.expand(it.bounds);
        return b;
    }();
    if (alongX) {
        plan.lineFrom = Vec2d{all.min.x - 1.0, all.min.y - 1.0};
        plan.lineTo = Vec2d{all.max.x + 1.0, all.min.y - 1.0};
    } else {
        plan.lineFrom = Vec2d{all.min.x - 1.0, all.min.y - 1.0};
        plan.lineTo = Vec2d{all.min.x - 1.0, all.max.y + 1.0};
    }
    plan.hasGuide = true;
    for (const QString& n : notes)
        plan.notes << n;
    planWiring(doc, plan);
    return plan;
}

// --------------------------------------------------------------- signature

std::vector<PinNet> electricalSignature(const Document& doc)
{
    const sch::Netlist nl = sch::buildNetlist(doc);
    std::map<QString, QString> m;
    for (const sch::NetEntry& net : nl.nets) {
        for (const sch::NetPin& p : net.pins) {
            QString key = p.designator + QStringLiteral("/") + p.pin;
            if (!p.sheet.isEmpty())
                key = p.sheet + QStringLiteral("|") + key;
            m[key] = net.name;
        }
    }
    for (const sch::OrphanPin& o : nl.orphans) {
        QString key = o.designator + QStringLiteral("/") + o.pin;
        if (!o.sheet.isEmpty())
            key = o.sheet + QStringLiteral("|") + key;
        if (m.find(key) == m.end())
            m[key] = QString(); // on no net
    }
    std::vector<PinNet> out;
    out.reserve(m.size());
    for (const auto& kv : m) {
        PinNet p;
        p.key = kv.first;
        p.net = kv.second;
        out.push_back(std::move(p));
    }
    return out;
}

// ---------------------------------------------------------------- écriture

bool boardRefusal(const Document& doc, QString* why)
{
    if (!doc.hasPcbTags())
        return false;
    if (why)
        *why = QStringLiteral(
            "this document is a BOARD (it carries pcb.* tags) — refused ON PURPOSE. On a board a "
            "net is a TAG (pcb.net), so moving a part changes no net but DETACHES the copper "
            "that ends on it, and vikiCAD has no \"unrouted net\" check yet to measure what "
            "would be detached — the proof this command is built on does not exist there. "
            "Moving parts is REPOSITION / ARRANGE (which claim no wiring either), dragging is "
            "PCBDRAG. ALIGN/DISTRIBUTE are delivered for the SCHEMATIC, where connectivity is "
            "geometry and can be measured before and after");
    return true;
}

Outcome applyPlan(Document& doc, const Plan& plan, bool checkWiring)
{
    Outcome out;
    if (!plan.ok) {
        out.refusal = plan.error;
        return out;
    }
    out.items = int(plan.moves.size());
    out.wires = int(plan.wires.size());

    if (plan.moves.empty() && plan.wires.empty()) {
        out.applied = true; // nothing was asked of the document
        out.nothingToDo = true;
        out.report << QStringLiteral("nothing to do — every item is already where the command "
                                     "would put it");
        return out;
    }

    const std::vector<PinNet> before = checkWiring ? electricalSignature(doc) : std::vector<PinNet>{};
    int pinCountBefore = int(before.size());
    int netCountBefore = 0;
    if (checkWiring) {
        std::map<QString, int> nets;
        for (const PinNet& p : before)
            if (!p.net.isEmpty())
                nets[p.net];
        netCountBefore = int(nets.size());
    }

    {
        TransactionScope tx(doc, plan.name.isEmpty() ? QStringLiteral("ARRANGE") : plan.name);

        for (const WireFollow& f : plan.wires) {
            auto* poly = dynamic_cast<PolylineEntity*>(doc.entity(f.id));
            if (!poly)
                continue;
            std::vector<PolyVertex> verts = poly->vertices();
            if (verts.size() != f.vertices.size())
                continue; // positional list; a mismatch is not a state we write
            Entity* e = doc.beginModify(f.id);
            if (!e)
                continue;
            for (size_t i = 0; i < verts.size(); ++i)
                verts[i].pos = f.vertices[i];
            auto* target = dynamic_cast<PolylineEntity*>(e);
            if (target)
                target->setVertices(std::move(verts));
            doc.endModify(f.id);
        }

        for (const Move& m : plan.moves) {
            if (nullDelta(m.delta))
                continue;
            for (const EntityId id : m.entities) {
                Entity* e = doc.beginModify(id);
                if (!e)
                    continue;
                e->transform(Xform2d::translation(m.delta));
                doc.endModify(id);
            }
        }

        if (checkWiring) {
            const std::vector<PinNet> after = electricalSignature(doc);
            const std::map<QString, QString> a = signatureMap(before);
            const std::map<QString, QString> b = signatureMap(after);
            QStringList changed;
            for (const auto& kv : a) {
                const auto it = b.find(kv.first);
                if (it == b.end()) {
                    changed << QStringLiteral("%1: '%2' → the pin is gone")
                                   .arg(kv.first,
                                        kv.second.isEmpty() ? QStringLiteral("(no net)")
                                                            : kv.second);
                } else if (it->second != kv.second) {
                    changed << QStringLiteral("%1: '%2' → '%3'")
                                   .arg(kv.first,
                                        kv.second.isEmpty() ? QStringLiteral("(no net)")
                                                            : kv.second,
                                        it->second.isEmpty() ? QStringLiteral("(no net)")
                                                              : it->second);
                }
            }
            for (const auto& kv : b)
                if (a.find(kv.first) == a.end())
                    changed << QStringLiteral("%1: a new pin appears on '%2'")
                                   .arg(kv.first,
                                        kv.second.isEmpty() ? QStringLiteral("(no net)")
                                                            : kv.second);
            if (!changed.isEmpty()) {
                tx.rollback();
                out.refusal =
                    QStringLiteral("%1 REFUSED — it would break the wiring. Nothing was written: "
                                   "the move was applied, the netlist re-read, and the signature "
                                   "differed.")
                        .arg(plan.name);
                out.changed = changed;
                out.refusal += QStringLiteral(" %1 pin(s) would change net (named below).")
                                   .arg(changed.size());
                return out;
            }
            out.wiringChecked = true;
            out.pinsBefore = out.pinsAfter = pinCountBefore;
            out.netsBefore = out.netsAfter = netCountBefore;
            out.signature =
                QStringLiteral("%1 net(s) · %2 pin(s) · identical before and after")
                    .arg(netCountBefore)
                    .arg(pinCountBefore);
        }
        tx.commit();
    }

    out.applied = true;
    for (const Move& m : plan.moves) {
        BBox2d moved = m.before;
        moved.min += m.delta;
        moved.max += m.delta;
        out.report << QStringLiteral("  %1 %2 → %3 · Δ(%4,%5)")
                          .arg(m.name, boxText(m.before), boxText(moved))
                          .arg(m.delta.x, 0, 'f', 3)
                          .arg(m.delta.y, 0, 'f', 3);
    }
    for (const WireFollow& f : plan.wires)
        out.report << QStringLiteral("  wire %1 follows: %2 vertex(es)").arg(f.id).arg(f.moved);
    for (const QString& n : plan.notes)
        out.report << QStringLiteral("  note: %1").arg(n);
    if (checkWiring)
        out.report << QStringLiteral("  wiring: %1").arg(out.signature);
    out.report << QStringLiteral("  one undo takes the whole arrangement back");
    return out;
}

} // namespace arrange
} // namespace viki
