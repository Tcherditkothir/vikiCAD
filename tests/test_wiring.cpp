#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <memory>
#include <vector>

#include <QStringList>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "sch/Geometry.h"
#include "sch/Netlist.h"
#include "sch/Wiring.h"

// S3.2 — the wiring layer: electrical snaps and the construction primitives.
//
// The rules locked here are the ones a netlist's correctness rests on:
//  * a point within 0.1 mm of a PIN TIP is snapped exactly onto it (and a point
//    at the symbol's centre — its LOCATION — is not a connection point at all);
//  * a wire end landing inside another wire gets a junction dot (T), three wires
//    meeting at a point get a dot, two crossing wires get NONE and stay apart;
//  * an electrical target beats the grid even when the grid point is nearer;
//  * NLABEL/POWER/PORT name the node they anchor on, POWER globally by name;
//  * a BUS is drawn and named but carries no net;
//  * one gesture = one transaction, so one undo takes the wire and its dots back.

using namespace viki;
using Catch::Approx;

namespace {

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Rig() { registerBuiltinCommands(processor); }

    CommandProcessor::Result run(const QString& s) { return processor.submit(s, true); }
    QStringList messages() const
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out;
    }
    QString joinedMessages() const { return messages().join(QLatin1Char('\n')); }
};

struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("test")); }
    ~OpenTx() { doc.commitTransaction(); }
};

// A pin as the symbol flattener produces one: body end -> electrical tip.
EntityId addPin(Document& doc, const Vec2d& body, const Vec2d& tip, const QString& ref,
                const QString& number)
{
    std::vector<PolyVertex> verts{PolyVertex{body, 0.0}, PolyVertex{tip, 0.0}};
    auto pin = std::make_unique<PolylineEntity>(std::move(verts), false);
    pin->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
    pin->setExtraValue(QStringLiteral("sch.tipx"), tip.x);
    pin->setExtraValue(QStringLiteral("sch.tipy"), tip.y);
    pin->setExtraValue(QStringLiteral("sch.comp"), ref);
    pin->setExtraValue(QStringLiteral("sch.pinnumber"), number);
    pin->setExtraValue(QStringLiteral("sch.compref"), QStringLiteral("R"));
    pin->setExtraValue(QStringLiteral("sch.compvalue"), QStringLiteral("10k"));
    return doc.addEntity(std::move(pin));
}

const Entity* roleEntity(const Document& doc, const QString& role, int fromEnd = 0)
{
    std::vector<const Entity*> hits;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("sch.role")).toString() == role)
            hits.push_back(e);
    }
    if (hits.empty())
        return nullptr;
    return hits[hits.size() - 1 - size_t(fromEnd)];
}

int countRole(const Document& doc, const QString& role)
{
    int n = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("sch.role")).toString() == role)
            ++n;
    }
    return n;
}

const sch::NetEntry* netOf(const sch::Netlist& nl, const QString& name)
{
    for (const sch::NetEntry& n : nl.nets)
        if (n.name == name)
            return &n;
    return nullptr;
}

bool hasPin(const sch::NetEntry& net, const QString& designator, const QString& pin)
{
    for (const sch::NetPin& p : net.pins)
        if (p.designator == designator && p.pin == pin)
            return true;
    return false;
}

} // namespace

TEST_CASE("wiring: a wire end 0.1 mm off a pin tip snaps onto it and connects", "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    // R's pin 1 tip is (17.46, 20). Start the wire 0.1 mm above it — the
    // documented snap tolerance — and run it away to the left.
    REQUIRE(rig.run(QStringLiteral("WIRE 17.46,20.1 5,20")).ok);

    const auto* wire = dynamic_cast<const PolylineEntity*>(
        roleEntity(rig.doc, QStringLiteral("wire")));
    REQUIRE(wire != nullptr);
    REQUIRE(wire->vertices().size() == 2);
    CHECK(wire->vertices().front().pos.x == Approx(17.46).margin(1e-9));
    CHECK(wire->vertices().front().pos.y == Approx(20.0).margin(1e-9));
    CHECK(rig.joinedMessages().contains(QStringLiteral("snapped to pin R1-1")));

    // The stored vertex is an EXACT coincidence: the netlist sees the pin and
    // the conductor as one node, so R1-1 is on a net, not orphaned.
    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    REQUIRE(nl.nets.size() == 1);
    CHECK(hasPin(nl.nets[0], QStringLiteral("R1"), QStringLiteral("1")));
    REQUIRE(nl.orphans.size() == 1); // R1-2, on the far side
    CHECK(nl.orphans[0].pin == QLatin1String("2"));
}

TEST_CASE("wiring: a wire stopping at the symbol centre does not snap (LOCATION is not a tip)",
          "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    // (20,20) is the insert point = the body centre, 2.54 mm from either tip.
    REQUIRE(rig.run(QStringLiteral("WIRE 20,20 20,32")).ok);

    const auto* wire = dynamic_cast<const PolylineEntity*>(
        roleEntity(rig.doc, QStringLiteral("wire")));
    REQUIRE(wire != nullptr);
    CHECK(wire->vertices().front().pos.x == Approx(20.0).margin(1e-12));
    CHECK(wire->vertices().front().pos.y == Approx(20.0).margin(1e-12));
    CHECK_FALSE(rig.joinedMessages().contains(QStringLiteral("snapped to pin")));

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.orphans.size() == 2); // R1-1 and R1-2, both floating
    CHECK(nl.nets.empty());
}

TEST_CASE("wiring: a snap further than 0.1 mm does not happen (the tolerance is documented)",
          "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 17.46,20.15 5,20.15")).ok); // 0.15 mm away
    const auto* wire = dynamic_cast<const PolylineEntity*>(
        roleEntity(rig.doc, QStringLiteral("wire")));
    REQUIRE(wire != nullptr);
    CHECK(wire->vertices().front().pos.y == Approx(20.15).margin(1e-12));

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.orphans.size() == 2); // nothing was connected
}

TEST_CASE("wiring: a wire end inside another wire gets a junction dot (T)", "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 27.62,20 50,20")).ok); // joins R1-2
    CHECK(countRole(rig.doc, QStringLiteral("junction")) == 0);

    REQUIRE(rig.run(QStringLiteral("WIRE 40,20 40,35")).ok); // T: end lands mid-wire
    CHECK(countRole(rig.doc, QStringLiteral("junction")) == 1);
    const auto* dot = dynamic_cast<const CircleEntity*>(
        roleEntity(rig.doc, QStringLiteral("junction")));
    REQUIRE(dot != nullptr);
    CHECK(dot->center().x == Approx(40.0).margin(1e-9));
    CHECK(dot->center().y == Approx(20.0).margin(1e-9));
    CHECK(rig.joinedMessages().contains(QStringLiteral("junction added at (40.000,20.000)")));

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    REQUIRE(nl.nets.size() == 1);
    CHECK(hasPin(nl.nets[0], QStringLiteral("R1"), QStringLiteral("2")));
}

TEST_CASE("wiring: two crossing wires get no dot and stay unconnected; a junction joins them",
          "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("WIRE 0,10 20,10")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 10,0 10,20")).ok); // crosses at (10,10)
    CHECK(countRole(rig.doc, QStringLiteral("junction")) == 0);
    CHECK(rig.joinedMessages().contains(QStringLiteral("NOT connected")));
    {
        OpenTx tx(rig.doc); // a pin at each wire end, as a symbol would give
        addPin(rig.doc, Vec2d{-5, 10}, Vec2d{0, 10}, QStringLiteral("R1"), QStringLiteral("1"));
        addPin(rig.doc, Vec2d{10, 25}, Vec2d{10, 20}, QStringLiteral("R2"), QStringLiteral("1"));
    }
    {
        const sch::Netlist nl = sch::buildNetlist(rig.doc);
        CHECK(nl.stats.junctions == 0);
        CHECK(nl.nets.size() == 2); // two separate nodes, as Altium reads it
    }

    // The junction is the explicit statement that this crossing IS a node.
    REQUIRE(rig.run(QStringLiteral("JUNCTION 10,10")).ok);
    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.stats.junctions == 1);
    REQUIRE(nl.nets.size() == 1);
    CHECK(hasPin(nl.nets[0], QStringLiteral("R1"), QStringLiteral("1")));
    CHECK(hasPin(nl.nets[0], QStringLiteral("R2"), QStringLiteral("1")));
}

TEST_CASE("wiring: JUNCTION is idempotent and reports the conductors it joins", "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("WIRE 0,0 20,0")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 10,0 10,10")).ok);
    REQUIRE(countRole(rig.doc, QStringLiteral("junction")) == 1); // automatic (T)

    REQUIRE(rig.run(QStringLiteral("JUNCTION 10,0")).ok);
    CHECK(countRole(rig.doc, QStringLiteral("junction")) == 1); // not duplicated
    CHECK(rig.joinedMessages().contains(QStringLiteral("already there")));

    // A dot away from everything is allowed but says what it does — nothing.
    REQUIRE(rig.run(QStringLiteral("JUNCTION 80,80")).ok);
    CHECK(countRole(rig.doc, QStringLiteral("junction")) == 2);
    CHECK(rig.joinedMessages().contains(QStringLiteral("a dot alone connects nothing")));
}

TEST_CASE("wiring: NLABEL names the node at its anchor and snaps onto the wire", "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("WIRE 0,0 20,0")).ok);
    {
        OpenTx tx(rig.doc);
        addPin(rig.doc, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("R1"), QStringLiteral("1"));
        addPin(rig.doc, Vec2d{25, 0}, Vec2d{20, 0}, QStringLiteral("R2"), QStringLiteral("1"));
    }
    // Anchor 0.05 mm off the wire: the label lands ON the conductor.
    REQUIRE(rig.run(QStringLiteral("NLABEL SIG 10,0.05")).ok);
    const auto* label = dynamic_cast<const TextEntity*>(
        roleEntity(rig.doc, QStringLiteral("netlabel")));
    REQUIRE(label != nullptr);
    CHECK(label->text() == QLatin1String("SIG"));
    CHECK(label->extra().value(QStringLiteral("sch.conny")).toDouble() == Approx(0.0).margin(1e-9));

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    REQUIRE(nl.nets.size() == 1);
    CHECK(nl.nets[0].name == QLatin1String("SIG"));
    CHECK(nl.nets[0].kind == QLatin1String("label"));
    CHECK(nl.nets[0].pins.size() == 2);
}

TEST_CASE("wiring: POWER joins by name globally, PORT names the node it anchors on", "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("WIRE 0,0 10,0")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 0,10 10,10")).ok);
    REQUIRE(rig.run(QStringLiteral("POWER VCC 0,0")).ok);
    REQUIRE(rig.run(QStringLiteral("POWER VCC 0,10")).ok); // a second VCC, elsewhere
    {
        OpenTx tx(rig.doc);
        addPin(rig.doc, Vec2d{15, 0}, Vec2d{10, 0}, QStringLiteral("R1"), QStringLiteral("1"));
        addPin(rig.doc, Vec2d{15, 10}, Vec2d{10, 10}, QStringLiteral("R2"), QStringLiteral("1"));
    }
    {
        const sch::Netlist nl = sch::buildNetlist(rig.doc);
        REQUIRE(nl.nets.size() == 1); // the two VCC ports are one global net
        CHECK(nl.nets[0].name == QLatin1String("VCC"));
        CHECK(nl.nets[0].kind == QLatin1String("power"));
        CHECK(nl.nets[0].pins.size() == 2);
    }

    // A port on a third wire, anchored at its LOCATION end.
    REQUIRE(rig.run(QStringLiteral("WIRE 0,20 10,20")).ok);
    REQUIRE(rig.run(QStringLiteral("PORT VOUT 10,20")).ok);
    {
        OpenTx tx(rig.doc);
        addPin(rig.doc, Vec2d{-5, 20}, Vec2d{0, 20}, QStringLiteral("R3"), QStringLiteral("1"));
    }
    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    const sch::NetEntry* out = netOf(nl, QStringLiteral("VOUT"));
    REQUIRE(out != nullptr);
    CHECK(out->kind == QLatin1String("port"));
    CHECK(hasPin(*out, QStringLiteral("R3"), QStringLiteral("1")));
}

TEST_CASE("wiring: a BUS is drawn and named, and carries no net", "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("BUS D 0,0 40,0")).ok);
    const auto* bus = dynamic_cast<const PolylineEntity*>(
        roleEntity(rig.doc, QStringLiteral("bus")));
    REQUIRE(bus != nullptr);
    CHECK(bus->width() > 0.0);
    CHECK(bus->extra().value(QStringLiteral("sch.busname")).toString() == QLatin1String("D"));
    REQUIRE(roleEntity(rig.doc, QStringLiteral("buslabel")) != nullptr);
    CHECK(dynamic_cast<const TextEntity*>(roleEntity(rig.doc, QStringLiteral("buslabel")))
              ->text() == QLatin1String("D"));

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.stats.buses == 1);
    CHECK(nl.stats.wires == 0);
    CHECK(nl.nets.empty()); // a bus is not a conductor
    CHECK(nl.orphans.empty());
}

TEST_CASE("wiring: an electrical target beats the grid, even when the grid point is nearer",
          "[wiring]")
{
    Rig rig;
    {
        OpenTx tx(rig.doc);
        addPin(rig.doc, Vec2d{0, 0}, Vec2d{10.03, 0.04}, QStringLiteral("R1"),
               QStringLiteral("1"));
    }
    const sch::ConductorSet set = sch::gatherConductors(rig.doc);
    sch::SnapOptions opt;
    opt.grid = 10.0; // the canvas's default step

    // Cursor EXACTLY on the grid node (10,0): 0.05 mm from the pin tip.
    const sch::WiringSnap s = sch::snapPoint(set, Vec2d{10.0, 0.0}, opt);
    CHECK(s.target == sch::SnapTarget::PinTip);
    CHECK(s.point.x == Approx(10.03).margin(1e-12));
    CHECK(s.point.y == Approx(0.04).margin(1e-12));
    // The grid only takes over when no electrical target is in reach.
    const sch::WiringSnap g = sch::snapPoint(set, Vec2d{10.0, 40.0}, opt);
    CHECK(g.target == sch::SnapTarget::Grid);
    CHECK(g.point.y == Approx(40.0).margin(1e-12));
    // Nothing near, no grid: the point is left alone.
    const sch::SnapOptions noGrid;
    const sch::WiringSnap n = sch::snapPoint(set, Vec2d{100.0, 40.0}, noGrid);
    CHECK(n.target == sch::SnapTarget::None);
    CHECK(n.point.x == Approx(100.0).margin(1e-12));
}

TEST_CASE("wiring: one gesture is one transaction — one undo takes back wire and dots",
          "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("WIRE 0,0 20,0")).ok);
    const size_t before = rig.doc.entityCount();

    REQUIRE(rig.run(QStringLiteral("WIRE 30,0 30,10")).ok); // nowhere near: no snap, no dot
    CHECK(rig.doc.entityCount() == before + 1);
    REQUIRE(rig.run(QStringLiteral("WIRE 10,0 10,10")).ok); // T on the first wire
    CHECK(rig.doc.entityCount() == before + 3);            // wire + its junction dot

    const QString undone = rig.doc.undo();
    CHECK(undone == QLatin1String("WIRE"));
    CHECK(rig.doc.entityCount() == before + 1); // the dot went back with its wire
    CHECK(countRole(rig.doc, QStringLiteral("junction")) == 0);
}

TEST_CASE("wiring: the whole scenario — 2 symbols, 3 wires, a junction and a label", "[wiring]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 60,20 180 NONE R2 4k7")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 27.62,20 40,20")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 40,20 52.38,20")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 40,20 40,32")).ok);
    REQUIRE(rig.run(QStringLiteral("JUNCTION 40,20")).ok);
    REQUIRE(rig.run(QStringLiteral("NLABEL SENSE 33,20")).ok);

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.stats.symbols == 2);
    CHECK(nl.stats.wires == 3);
    CHECK(nl.stats.junctions == 1);
    CHECK(nl.stats.labels == 1);
    REQUIRE(nl.nets.size() == 1);
    CHECK(nl.nets[0].name == QLatin1String("SENSE"));
    CHECK(nl.nets[0].pins.size() == 2);
    CHECK(hasPin(nl.nets[0], QStringLiteral("R1"), QStringLiteral("2")));
    CHECK(hasPin(nl.nets[0], QStringLiteral("R2"), QStringLiteral("2")));
    // R1-1 and R2-1 are on the far sides, unconnected: two orphan pins.
    REQUIRE(nl.orphans.size() == 2);
    CHECK(nl.orphans[0].designator == QLatin1String("R1"));
    CHECK(nl.orphans[0].pin == QLatin1String("1"));
    CHECK(nl.orphans[1].designator == QLatin1String("R2"));
    CHECK(nl.orphans[1].pin == QLatin1String("1"));
}

TEST_CASE("wiring: a wire between two pins sprouts no junction dots", "[wiring]")
{
    // Three conductors meet at each pin (pin + wire), but pins are not dots:
    // only wire-to-wire nodes get one, and there is a single wire here.
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 60,20 180 NONE R2 4k7")).ok);
    REQUIRE(rig.run(QStringLiteral("WIRE 27.62,20 52.38,20")).ok);
    CHECK(countRole(rig.doc, QStringLiteral("junction")) == 0);

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    REQUIRE(nl.nets.size() == 1);
    CHECK(nl.nets[0].pins.size() == 2);
}
