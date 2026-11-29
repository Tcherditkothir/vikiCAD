#include "sch/Wiring.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"

namespace viki {
namespace sch {
namespace {

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

QString mm(double v)
{
    return QString::number(v, 'f', 3);
}

double dist(const Vec2d& a, const Vec2d& b)
{
    return std::hypot(a.x - b.x, a.y - b.y);
}

std::vector<PolyVertex> toVertices(const std::vector<Vec2d>& pts)
{
    std::vector<PolyVertex> out;
    out.reserve(pts.size());
    for (const Vec2d& p : pts)
        out.push_back(PolyVertex{p, 0.0});
    return out;
}

// A dot that already exists within coincidence is not added twice: a junction
// is a statement about a node, and saying it twice says nothing more.
const Conductor kNoConductor; // returned when the new wire cannot be found back

bool hasJunctionAt(const ConductorSet& set, const Vec2d& p)
{
    for (const Vec2d& j : set.junctions)
        if (samePoint(j, p))
            return true;
    return false;
}

int countJoining(const ConductorSet& set, const Vec2d& p)
{
    std::vector<int> all = conductorsAt(set, p);
    const std::vector<int> through = wiresThrough(set, p);
    for (const int i : through)
        if (std::find(all.begin(), all.end(), i) == all.end())
            all.push_back(i);
    return int(all.size());
}

// The gesture's messages. Kept here so the CLI, the IPC reply and the GUI bar
// print one identical sentence per wire end.
QString snapNote(const QString& what, const WiringSnap& s)
{
    switch (s.target) {
    case SnapTarget::None:
        return QString();
    case SnapTarget::PinTip:
        return QStringLiteral("%1 %2 snapped to pin %3-%4 (moved %5 mm)")
            .arg(what, coord(s.raw), s.designator, s.pin, mm(s.moved()));
    case SnapTarget::Junction:
        return QStringLiteral("%1 %2 snapped to a junction (moved %3 mm)")
            .arg(what, coord(s.raw), mm(s.moved()));
    case SnapTarget::WireVertex:
        return QStringLiteral("%1 %2 snapped to a wire vertex (moved %3 mm)")
            .arg(what, coord(s.raw), mm(s.moved()));
    case SnapTarget::WireInterior:
        return QStringLiteral("%1 %2 snapped onto a wire (moved %3 mm)")
            .arg(what, coord(s.raw), mm(s.moved()));
    case SnapTarget::Grid:
        return QStringLiteral("%1 %2 snapped to the grid (moved %3 mm)")
            .arg(what, coord(s.raw), mm(s.moved()));
    }
    return QString();
}

} // namespace

QString snapTargetName(SnapTarget t)
{
    switch (t) {
    case SnapTarget::Junction:
        return QStringLiteral("junction");
    case SnapTarget::PinTip:
        return QStringLiteral("pin");
    case SnapTarget::WireVertex:
        return QStringLiteral("wire-vertex");
    case SnapTarget::WireInterior:
        return QStringLiteral("wire");
    case SnapTarget::Grid:
        return QStringLiteral("grid");
    case SnapTarget::None:
        break;
    }
    return QStringLiteral("none");
}

double WiringSnap::moved() const
{
    return dist(raw, point);
}

WiringSnap snapPoint(const ConductorSet& set, const Vec2d& raw, const SnapOptions& opt)
{
    WiringSnap s;
    s.raw = raw;
    s.point = raw;
    if (!opt.enabled)
        return s;

    const double tol = opt.tolerance > 0.0 ? opt.tolerance : kSnapTol;
    // The boundary is INCLUSIVE, and with a hair of slack: 0.1 mm typed by a
    // user is 0.1000000000000000142 in binary, and a wire "0.1 mm from the pin"
    // must snap (that is the documented tolerance, not a near miss).
    const double reach = tol + kCoincidentTol;
    // Best candidate per kind, then the priority order. `best` keeps the
    // distance so "nearest wins" holds inside a kind.
    double bestDist = std::numeric_limits<double>::max();

    // 1. junction
    for (const Vec2d& j : set.junctions) {
        const double d = dist(j, raw);
        if (d <= reach && d < bestDist) {
            bestDist = d;
            s.point = j;
            s.target = SnapTarget::Junction;
        }
    }
    if (s.target == SnapTarget::Junction)
        return s;

    // 2. pin tip — the END of the pin, never its body end (LOCATION)
    for (const Conductor& c : set.conductors) {
        if (!c.pin || c.pts.size() < 2)
            continue;
        const Vec2d& tip = c.pts.back();
        const double d = dist(tip, raw);
        if (d <= reach && d < bestDist) {
            bestDist = d;
            s.point = tip;
            s.target = SnapTarget::PinTip;
            s.entity = c.id;
            s.designator = c.designator;
            s.pin = c.pinnumber;
        }
    }
    if (s.target == SnapTarget::PinTip)
        return s;

    // 3. wire vertex
    for (const Conductor& c : set.conductors) {
        if (c.pin)
            continue;
        for (const Vec2d& v : c.pts) {
            const double d = dist(v, raw);
            if (d <= reach && d < bestDist) {
                bestDist = d;
                s.point = v;
                s.target = SnapTarget::WireVertex;
                s.entity = c.id;
            }
        }
    }
    if (s.target == SnapTarget::WireVertex)
        return s;

    // 4. wire interior (foot of the perpendicular)
    for (const Conductor& c : set.conductors) {
        if (c.pin)
            continue;
        for (size_t k = 0; k + 1 < c.pts.size(); ++k) {
            double d = 0.0, len = 0.0;
            const double t = projectOnSegment(raw, c.pts[k], c.pts[k + 1], &d, &len);
            if (len <= 0.0 || d > reach || d >= bestDist)
                continue;
            bestDist = d;
            s.point = Vec2d{c.pts[k].x + t * (c.pts[k + 1].x - c.pts[k].x),
                            c.pts[k].y + t * (c.pts[k + 1].y - c.pts[k].y)};
            s.target = SnapTarget::WireInterior;
            s.entity = c.id;
        }
    }
    if (s.target == SnapTarget::WireInterior)
        return s;

    // 5. grid — only when nothing electrical is in reach
    if (opt.grid > 0.0) {
        const Vec2d g{std::round(raw.x / opt.grid) * opt.grid,
                      std::round(raw.y / opt.grid) * opt.grid};
        if (dist(g, raw) <= reach) {
            s.point = g;
            s.target = SnapTarget::Grid;
        }
    }
    return s;
}

// ------------------------------------------------------------------- WIRE

WiringResult addWire(Document& doc, const std::vector<Vec2d>& rawPoints, const SnapOptions& opt)
{
    WiringResult res;
    if (rawPoints.size() < 2) {
        res.error = QStringLiteral("give at least two points (x,y x,y ...)");
        return res;
    }
    {
        ConductorSet set = gatherConductors(doc);
        std::vector<Vec2d> pts;
        pts.reserve(rawPoints.size());
        for (size_t i = 0; i < rawPoints.size(); ++i) {
            const WiringSnap s = snapPoint(set, rawPoints[i], opt);
            const QString what = i == 0 ? QStringLiteral("start")
                                        : (i + 1 == rawPoints.size() ? QStringLiteral("end")
                                                                     : QStringLiteral("vertex %1").arg(i + 1));
            const QString note = snapNote(what, s);
            if (!note.isEmpty())
                res.notes << note;
            pts.push_back(s.point);
        }
        for (size_t i = 1; i < pts.size(); ++i) {
            if (samePoint(pts[i - 1], pts[i])) {
                res.error = QStringLiteral("two consecutive points are the same after snapping (%1) — "
                                           "a zero-length wire connects nothing")
                                .arg(coord(pts[i]));
                return res;
            }
        }

        const bool ownedTx = !doc.inTransaction();
        if (ownedTx)
            doc.beginTransaction(QStringLiteral("WIRE"));
        auto wire = std::make_unique<PolylineEntity>(toVertices(pts), false);
        wire->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("wire"));
        res.id = doc.addEntity(std::move(wire));

        // Automatic junctions — the SAME rule the netlist applies, read back
        // from the document we just wrote. A conductor ENDING inside another
        // wire's segment is a T and Altium dots it; two segment INTERIORS
        // crossing are not connected and get no dot.
        ConductorSet after = gatherConductors(doc);
        std::vector<Vec2d> dots;
        const Conductor& mine = [&]() -> const Conductor& {
            for (const Conductor& c : after.conductors)
                if (c.id == res.id)
                    return c;
            return kNoConductor;
        }();

        const auto wantDot = [&dots](const Vec2d& p) {
            for (const Vec2d& q : dots)
                if (samePoint(q, p))
                    return false;
            dots.push_back(p);
            return true;
        };

        // (a) my vertices landing strictly inside another wire
        for (const Vec2d& p : mine.pts) {
            const std::vector<int> through = wiresThrough(after, p);
            bool onOther = false;
            for (const int i : through)
                if (after.conductors[size_t(i)].id != res.id)
                    onOther = true;
            if (onOther)
                wantDot(p);
        }
        // (b) another wire's ENDPOINT landing strictly inside one of my segments
        for (const Conductor& c : after.conductors) {
            if (c.id == res.id || c.pin)
                continue;
            for (const Vec2d& p : c.pts) {
                for (size_t k = 0; k + 1 < mine.pts.size(); ++k) {
                    double d = 0.0, len = 0.0;
                    const double t =
                        projectOnSegment(p, mine.pts[k], mine.pts[k + 1], &d, &len);
                    if (len > 0.0 && d <= kCoincidentTol && t * len > kCoincidentTol
                        && (1.0 - t) * len > kCoincidentTol) {
                        wantDot(p);
                        break;
                    }
                }
            }
        }

        // (c) three or more WIRE conductors meeting at one of my vertices: a
        // node (pins are not counted — a pin and its wire need no dot, which is
        // why a wire between two pins does not sprout two of them).
        for (const Vec2d& p : mine.pts) {
            std::vector<EntityId> wires;
            for (const int i : conductorsAt(after, p)) {
                const Conductor& c = after.conductors[size_t(i)];
                if (!c.pin
                    && std::find(wires.begin(), wires.end(), c.id) == wires.end())
                    wires.push_back(c.id);
            }
            for (const int i : wiresThrough(after, p)) {
                const Conductor& c = after.conductors[size_t(i)];
                if (std::find(wires.begin(), wires.end(), c.id) == wires.end())
                    wires.push_back(c.id);
            }
            if (wires.size() >= 3)
                wantDot(p);
        }

        for (const Vec2d& p : dots) {
            if (hasJunctionAt(after, p))
                continue;
            auto dot = std::make_unique<CircleEntity>(p, kJunctionRadius);
            dot->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("junction"));
            dot->setExtraValue(QStringLiteral("sch.note"),
                               QStringLiteral("automatic (wiring)"));
            doc.addEntity(std::move(dot));
            ++res.junctions;
            res.notes << QStringLiteral("junction added at %1 (%2 conductors at that point)")
                             .arg(coord(p))
                             .arg(countJoining(after, p));
        }

        // Crossings: two interiors, no dot, NOT connected. Say it, with the
        // remedy, so nobody believes a crossing is a connection.
        for (const Conductor& c : after.conductors) {
            if (c.id == res.id || c.pin)
                continue;
            for (size_t k = 0; k + 1 < mine.pts.size(); ++k) {
                for (size_t m = 0; m + 1 < c.pts.size(); ++m) {
                    // segment intersection, both strictly interior
                    const Vec2d p0 = mine.pts[k], p1 = mine.pts[k + 1];
                    const Vec2d q0 = c.pts[m], q1 = c.pts[m + 1];
                    const double rx = p1.x - p0.x, ry = p1.y - p0.y;
                    const double sx = q1.x - q0.x, sy = q1.y - q0.y;
                    const double den = rx * sy - ry * sx;
                    if (std::abs(den) < 1e-12)
                        continue;
                    const double t = ((q0.x - p0.x) * sy - (q0.y - p0.y) * sx) / den;
                    const double u = ((q0.x - p0.x) * ry - (q0.y - p0.y) * rx) / den;
                    if (t <= 1e-9 || t >= 1.0 - 1e-9 || u <= 1e-9 || u >= 1.0 - 1e-9)
                        continue;
                    const Vec2d x{p0.x + t * rx, p0.y + t * ry};
                    res.notes << QStringLiteral("crossing at %1 left without a junction: the two "
                                                "wires are NOT connected (JUNCTION %2 joins them)")
                                     .arg(coord(x), coord(x));
                }
            }
        }

        if (ownedTx)
            doc.commitTransaction();

        double length = 0.0;
        for (size_t i = 1; i < pts.size(); ++i)
            length += dist(pts[i - 1], pts[i]);
        res.notes << QStringLiteral("wire: %1 vertices, %2 mm%3")
                         .arg(pts.size())
                         .arg(mm(length))
                         .arg(res.junctions > 0
                                  ? QStringLiteral(", %1 junction(s) added automatically")
                                        .arg(res.junctions)
                                  : QString());
    }
    res.ok = true;
    return res;
}

// --------------------------------------------------------------- JUNCTION

WiringResult addJunction(Document& doc, const Vec2d& raw, const SnapOptions& opt)
{
    WiringResult res;
    ConductorSet set = gatherConductors(doc);
    const WiringSnap s = snapPoint(set, raw, opt);
    const QString note = snapNote(QStringLiteral("point"), s);
    if (!note.isEmpty())
        res.notes << note;

    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(QStringLiteral("sch.role")).toString()
                      != QLatin1String("junction"))
            continue;
        const auto* circle = dynamic_cast<const CircleEntity*>(e);
        if (circle && samePoint(circle->center(), s.point, opt.tolerance)) {
            res.ok = true;
            res.id = id;
            res.junctions = 1;
            res.conductors = countJoining(set, s.point);
            res.notes << QStringLiteral("a junction is already there at %1 — not duplicated (%2 "
                                        "conductors at that point)")
                             .arg(coord(s.point))
                             .arg(res.conductors);
            return res;
        }
    }

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("JUNCTION"));
    auto dot = std::make_unique<CircleEntity>(s.point, kJunctionRadius);
    dot->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("junction"));
    res.id = doc.addEntity(std::move(dot));
    if (ownedTx)
        doc.commitTransaction();

    res.ok = true;
    res.junctions = 1;
    res.conductors = countJoining(set, s.point);
    res.notes << QStringLiteral("junction at %1: %2 conductors at that point")
                     .arg(coord(s.point))
                     .arg(res.conductors);
    if (res.conductors < 2)
        res.notes << QStringLiteral("junction at %1 joins %2 conductor(s) — a dot alone connects "
                                    "nothing")
                         .arg(coord(s.point))
                         .arg(res.conductors);
    return res;
}

// ----------------------------------------------------------------- names

namespace {

// Anchor a named text at `anchor`: the text itself is offset so it does not sit
// on the wire (the importer's convention), while sch.connx/conny carries the
// electrical anchor the netlist reads.
EntityId addAnchoredText(Document& doc, const QString& name, const Vec2d& anchor,
                         double height, double offsetX, double offsetY, const char* role)
{
    auto t = std::make_unique<TextEntity>(Vec2d{anchor.x + offsetX, anchor.y + offsetY}, height,
                                          0.0, name);
    t->setExtraValue(QStringLiteral("sch.role"), QString::fromLatin1(role));
    t->setExtraValue(QStringLiteral("sch.connx"), anchor.x);
    t->setExtraValue(QStringLiteral("sch.conny"), anchor.y);
    return doc.addEntity(std::move(t));
}

WiringResult anchoredResult(const WiringSnap& s, const QString& spelled, const QString& name,
                            const QString& note)
{
    WiringResult res;
    if (!note.isEmpty())
        res.notes << note;
    if (!s.hit())
        res.notes << QStringLiteral("%1 '%2' at %3 attaches to no conductor — NETLIST will report "
                                    "it as unattached")
                         .arg(spelled, name, coord(s.point));
    return res;
}

} // namespace

WiringResult addNetLabel(Document& doc, const QString& name, const Vec2d& raw, double height,
                         const SnapOptions& opt)
{
    WiringResult res;
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        res.error = QStringLiteral("a net label needs a name");
        return res;
    }
    ConductorSet set = gatherConductors(doc);
    const WiringSnap s = snapPoint(set, raw, opt);

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("NLABEL"));
    // Lifted by a quarter em, Altium's convention for a horizontal label.
    const EntityId id = addAnchoredText(doc, trimmed, s.point, height, 0.0, height * 0.25,
                                        "netlabel");
    if (ownedTx)
        doc.commitTransaction();

    const WiringResult tail =
        anchoredResult(s, QStringLiteral("net label"), trimmed,
                       snapNote(QStringLiteral("anchor"), s));
    res.notes += tail.notes;
    res.ok = true;
    res.id = id;
    res.conductors = countJoining(set, s.point);
    res.notes << QStringLiteral("net label '%1' anchored at %2 (%3 conductors)")
                     .arg(trimmed, coord(s.point))
                     .arg(res.conductors);
    return res;
}

WiringResult addPowerPort(Document& doc, const QString& name, const Vec2d& raw, double height,
                          const SnapOptions& opt)
{
    WiringResult res;
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        res.error = QStringLiteral("a power port needs a net name (VCC, GND, +3V3 ...)");
        return res;
    }
    ConductorSet set = gatherConductors(doc);
    const WiringSnap s = snapPoint(set, raw, opt);

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("POWER"));
    // The importer's style-0 glyph: a ring just above the anchor.
    const double bar = std::max(height * 1.2, 1.2);
    auto ring = std::make_unique<CircleEntity>(Vec2d{s.point.x, s.point.y + bar * 0.4},
                                              bar * 0.45);
    ring->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("powerglyph"));
    doc.addEntity(std::move(ring));
    const EntityId id = addAnchoredText(doc, trimmed, s.point, height, bar * 0.75, 0.0,
                                        "powerport");
    if (ownedTx)
        doc.commitTransaction();

    const WiringResult tail =
        anchoredResult(s, QStringLiteral("power port"), trimmed,
                       snapNote(QStringLiteral("anchor"), s));
    res.notes += tail.notes;
    res.ok = true;
    res.id = id;
    res.conductors = countJoining(set, s.point);
    res.notes << QStringLiteral("power port '%1' anchored at %2 (%3 conductors, global name)")
                     .arg(trimmed, coord(s.point))
                     .arg(res.conductors);
    return res;
}

WiringResult addPort(Document& doc, const QString& name, const Vec2d& raw, double width,
                     const SnapOptions& opt)
{
    WiringResult res;
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        res.error = QStringLiteral("a port needs a name");
        return res;
    }
    ConductorSet set = gatherConductors(doc);
    const WiringSnap s = snapPoint(set, raw, opt);

    const double h = 2.0;
    const double w = width > 0.0 ? width : std::max(h * 1.5, 6.0);
    const double ht = h * 1.4;
    const double tip = std::min(w, ht) * 0.4;
    const Vec2d loc = s.point;

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("PORT"));
    // Bidirectional body: a pentagon notched on both sides (importer io=0).
    const std::vector<Vec2d> shape{
        {loc.x, loc.y + ht * 0.5}, {loc.x + tip, loc.y + ht},
        {loc.x + w - tip, loc.y + ht}, {loc.x + w, loc.y + ht * 0.5},
        {loc.x + w - tip, loc.y}, {loc.x + tip, loc.y}};
    auto body = std::make_unique<PolylineEntity>(toVertices(shape), true);
    body->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("portglyph"));
    doc.addEntity(std::move(body));

    const EntityId id = addAnchoredText(doc, trimmed, loc, h, tip + 0.3, ht * 0.2, "port");
    // Altium anchors a port at LOCATION on some sheets and at the far flat end
    // of the body on others: both candidates are kept, the netlist takes the
    // one that lands on a conductor.
    if (Entity* e = doc.entity(id)) {
        e->setExtraValue(QStringLiteral("sch.connx2"), loc.x + w);
        e->setExtraValue(QStringLiteral("sch.conny2"), loc.y);
    }
    if (ownedTx)
        doc.commitTransaction();

    const WiringResult tail =
        anchoredResult(s, QStringLiteral("port"), trimmed,
                       snapNote(QStringLiteral("anchor"), s));
    res.notes += tail.notes;
    res.ok = true;
    res.id = id;
    res.conductors = countJoining(set, s.point);
    res.notes << QStringLiteral("port '%1' anchored at %2, body to %3 (%4 conductors)")
                     .arg(trimmed, coord(loc), coord(Vec2d{loc.x + w, loc.y}))
                     .arg(res.conductors);
    return res;
}

// -------------------------------------------------------------------- BUS

WiringResult addBus(Document& doc, const QString& name, const std::vector<Vec2d>& points,
                    const SnapOptions& opt)
{
    WiringResult res;
    const QString trimmed = name.trimmed();
    if (points.size() < 2) {
        res.error = QStringLiteral("a bus needs at least two points (x,y x,y ...)");
        return res;
    }
    if (trimmed.isEmpty()) {
        res.error = QStringLiteral("a bus needs a name (D, ADDR, DATA[0..7] ...)");
        return res;
    }
    ConductorSet set = gatherConductors(doc);
    std::vector<Vec2d> pts;
    pts.reserve(points.size());
    for (size_t i = 0; i < points.size(); ++i) {
        const WiringSnap s = snapPoint(set, points[i], opt);
        const QString note = snapNote(i == 0 ? QStringLiteral("start")
                                            : (i + 1 == points.size() ? QStringLiteral("end")
                                                                      : QStringLiteral("vertex")),
                                      s);
        if (!note.isEmpty())
            res.notes << note;
        pts.push_back(s.point);
    }

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("BUS"));
    auto bus = std::make_unique<PolylineEntity>(toVertices(pts), false);
    bus->setWidth(0.6); // a bus is drawn heavier than a wire, as Altium does
    bus->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("bus"));
    bus->setExtraValue(QStringLiteral("sch.busname"), trimmed);
    res.id = doc.addEntity(std::move(bus));

    // The bus is NAMED: the label is a text entity of its own (role "buslabel"),
    // anchored on the first point. The netlist ignores it on purpose — a bus
    // carries members, not a net, and member expansion is S4's.
    auto label = std::make_unique<TextEntity>(Vec2d{pts.front().x, pts.front().y + 1.0}, 2.0,
                                              0.0, trimmed);
    label->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("buslabel"));
    label->setExtraValue(QStringLiteral("sch.busname"), trimmed);
    label->setExtraValue(QStringLiteral("sch.connx"), pts.front().x);
    label->setExtraValue(QStringLiteral("sch.conny"), pts.front().y);
    doc.addEntity(std::move(label));
    if (ownedTx)
        doc.commitTransaction();

    res.ok = true;
    double length = 0.0;
    for (size_t i = 1; i < pts.size(); ++i)
        length += dist(pts[i - 1], pts[i]);
    res.notes << QStringLiteral("bus '%1': %2 vertices, %3 mm (drawn, named; members are not "
                                "expanded in S3)")
                     .arg(trimmed)
                     .arg(pts.size())
                     .arg(mm(length));
    return res;
}

} // namespace sch
} // namespace viki
