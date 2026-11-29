#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/SchDocIo.h"
#include "sch/Netlist.h"

// S2 — electrical connectivity, recomputed on demand from the geometry and the
// `sch.*` tags the Altium importer leaves in each entity's extra() bag.
//
// The documents below are built directly (no .SchDoc needed) so each rule of
// the net builder is isolated and named: coincidence, T junction, junction dot,
// crossing without junction, label/power/port name joining, orphan pins.

using namespace viki;

namespace {

// addEntity() is only legal inside an open transaction (Document.cpp asserts
// it), so every test builds its document under one and commits on the way out.
struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("test")); }
    ~OpenTx() { doc.commitTransaction(); }
};

EntityId addWire(Document& doc, std::vector<Vec2d> pts)
{
    std::vector<PolyVertex> verts;
    for (const Vec2d& p : pts)
        verts.push_back(PolyVertex{p, 0.0});
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), false);
    poly->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("wire"));
    return doc.addEntity(std::move(poly));
}

// A pin drawn from its body end to its electrical tip; `tip` is what connects.
EntityId addPin(Document& doc, const Vec2d& body, const Vec2d& tip, const QString& ref,
                const QString& number, const QString& name = QString())
{
    std::vector<PolyVertex> verts{PolyVertex{body, 0.0}, PolyVertex{tip, 0.0}};
    auto pin = std::make_unique<PolylineEntity>(std::move(verts), false);
    pin->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
    pin->setExtraValue(QStringLiteral("sch.tipx"), tip.x);
    pin->setExtraValue(QStringLiteral("sch.tipy"), tip.y);
    pin->setExtraValue(QStringLiteral("sch.comp"), ref);
    pin->setExtraValue(QStringLiteral("sch.pinnumber"), number);
    pin->setExtraValue(QStringLiteral("sch.pinname"), name);
    pin->setExtraValue(QStringLiteral("sch.compref"), QStringLiteral("R"));
    pin->setExtraValue(QStringLiteral("sch.compvalue"), QStringLiteral("10k"));
    return doc.addEntity(std::move(pin));
}

EntityId addAnchorText(Document& doc, const QString& role, const QString& text, const Vec2d& at,
                       const QString& second = QString())
{
    auto t = std::make_unique<TextEntity>(at, 1.5, 0.0, text);
    t->setExtraValue(QStringLiteral("sch.role"), role);
    t->setExtraValue(QStringLiteral("sch.connx"), at.x);
    t->setExtraValue(QStringLiteral("sch.conny"), at.y);
    if (!second.isEmpty()) {
        // Ports: the second candidate is the far end of the body ("x,y").
        const QStringList xy = second.split(QLatin1Char(','));
        t->setExtraValue(QStringLiteral("sch.connx2"), xy.at(0).toDouble());
        t->setExtraValue(QStringLiteral("sch.conny2"), xy.at(1).toDouble());
    }
    return doc.addEntity(std::move(t));
}

EntityId addJunction(Document& doc, const Vec2d& at)
{
    auto c = std::make_unique<CircleEntity>(at, 0.45);
    c->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("junction"));
    return doc.addEntity(std::move(c));
}

const sch::NetEntry* netOf(const sch::Netlist& nl, const QString& name)
{
    for (const sch::NetEntry& n : nl.nets)
        if (n.name == name)
            return &n;
    return nullptr;
}

} // namespace

TEST_CASE("NETLIST: a wire joins the two pin tips it reaches, a label names the net", "[netlist]")
{
    Document doc;
    OpenTx tx(doc);
    addPin(doc, Vec2d{0, 0}, Vec2d{5, 0}, QStringLiteral("R1"), QStringLiteral("1"));
    addPin(doc, Vec2d{20, 0}, Vec2d{15, 0}, QStringLiteral("R2"), QStringLiteral("1"));
    addWire(doc, {Vec2d{5, 0}, Vec2d{15, 0}});
    addAnchorText(doc, QStringLiteral("netlabel"), QStringLiteral("SIG"), Vec2d{10, 0});

    const sch::Netlist nl = sch::buildNetlist(doc);
    REQUIRE(nl.stats.pins == 2);
    REQUIRE(nl.stats.pinsWithComponent == 2);
    REQUIRE(nl.nets.size() == 1);
    REQUIRE(nl.nets[0].name == QLatin1String("SIG"));
    REQUIRE(nl.nets[0].kind == QLatin1String("label"));
    REQUIRE(nl.nets[0].pins.size() == 2);
    REQUIRE(nl.orphans.empty());
    // One net, two pins: the pins are counted once and only once.
    REQUIRE(int(nl.nets[0].pins.size() + nl.orphans.size()) == nl.stats.pins);
}

TEST_CASE("NETLIST: a wire endpoint landing inside another wire joins it (T)", "[netlist]")
{
    Document doc;
    OpenTx tx(doc);
    addPin(doc, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("R1"), QStringLiteral("1"));
    addPin(doc, Vec2d{10, 5}, Vec2d{10, 0}, QStringLiteral("R2"), QStringLiteral("2"));
    addWire(doc, {Vec2d{0, 0}, Vec2d{20, 0}});
    addWire(doc, {Vec2d{10, 0}, Vec2d{10, 0.0001}}); // a stub whose end sits mid-segment
    addPin(doc, Vec2d{10, 9}, Vec2d{10, 0.0001}, QStringLiteral("C1"), QStringLiteral("1"));

    const sch::Netlist nl = sch::buildNetlist(doc);
    REQUIRE(nl.nets.size() == 1);
    REQUIRE(nl.nets[0].pins.size() == 3);
}

TEST_CASE("NETLIST: two crossing wires do NOT join without a junction", "[netlist]")
{
    Document doc;
    OpenTx tx(doc);
    addPin(doc, Vec2d{-5, 10}, Vec2d{0, 10}, QStringLiteral("R1"), QStringLiteral("1"));
    addPin(doc, Vec2d{10, -5}, Vec2d{10, 0}, QStringLiteral("R2"), QStringLiteral("1"));
    addWire(doc, {Vec2d{0, 10}, Vec2d{20, 10}});
    addWire(doc, {Vec2d{10, 0}, Vec2d{10, 20}});
    addAnchorText(doc, QStringLiteral("netlabel"), QStringLiteral("A"), Vec2d{0, 10});
    addAnchorText(doc, QStringLiteral("netlabel"), QStringLiteral("B"), Vec2d{10, 20});

    const sch::Netlist nl = sch::buildNetlist(doc);
    REQUIRE(nl.nets.size() == 2);
    for (const sch::NetEntry& n : nl.nets)
        REQUIRE(n.pins.size() == 1);
    CHECK(netOf(nl, QStringLiteral("A")) != nullptr);
    CHECK(netOf(nl, QStringLiteral("B")) != nullptr);

    // Same drawing, one junction dot: the crossing becomes one node, and BOTH
    // labels ride on it (the conflict is reported through `labels`).
    addJunction(doc, Vec2d{10, 10});
    const sch::Netlist joined = sch::buildNetlist(doc);
    REQUIRE(joined.nets.size() == 1);
    REQUIRE(joined.nets[0].pins.size() == 2);
    CHECK(joined.nets[0].labels.size() == 2);
}

TEST_CASE("NETLIST: power ports and hierarchical ports join by name", "[netlist]")
{
    Document doc;
    OpenTx tx(doc);
    // Two separate stubs, each with its own pin, joined only by the port name.
    addPin(doc, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("U1"), QStringLiteral("1"));
    addWire(doc, {Vec2d{0, 0}, Vec2d{5, 0}});
    addAnchorText(doc, QStringLiteral("powerport"), QStringLiteral("GND"), Vec2d{5, 0});
    addPin(doc, Vec2d{95, 0}, Vec2d{100, 0}, QStringLiteral("U2"), QStringLiteral("7"));
    addWire(doc, {Vec2d{100, 0}, Vec2d{105, 0}});
    addAnchorText(doc, QStringLiteral("powerport"), QStringLiteral("GND"), Vec2d{105, 0});

    const sch::Netlist nl = sch::buildNetlist(doc);
    REQUIRE(nl.stats.powerPorts == 2);
    REQUIRE(nl.nets.size() == 1);
    CHECK(nl.nets[0].name == QLatin1String("GND"));
    CHECK(nl.nets[0].kind == QLatin1String("power"));
    CHECK(nl.nets[0].pins.size() == 2);

    // Same for a port: same name, one net.
    Document doc2;
    OpenTx tx2(doc2);
    addPin(doc2, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("U1"), QStringLiteral("3"));
    addAnchorText(doc2, QStringLiteral("port"), QStringLiteral("LED_R"), Vec2d{0, 0});
    addPin(doc2, Vec2d{50, 0}, Vec2d{45, 0}, QStringLiteral("R9"), QStringLiteral("1"));
    addAnchorText(doc2, QStringLiteral("port"), QStringLiteral("LED_R"), Vec2d{45, 0});
    const sch::Netlist n2 = sch::buildNetlist(doc2);
    REQUIRE(n2.nets.size() == 1);
    CHECK(n2.nets[0].name == QLatin1String("LED_R"));
    CHECK(n2.nets[0].kind == QLatin1String("port"));
    CHECK(n2.nets[0].pins.size() == 2);
}

TEST_CASE("NETLIST: a port anchors at whichever end of its body lands on a conductor",
          "[netlist]")
{
    // Altium sheets anchor some ports at LOCATION and others at the far flat end
    // of the body (measured on S5M0PCBA1: 23 vs 17, 4 with both). Both candidates
    // are carried by the importer; the builder takes the one that connects.
    Document doc;
    OpenTx tx(doc);
    addPin(doc, Vec2d{40, 0}, Vec2d{30, 0}, QStringLiteral("U1"), QStringLiteral("2"));
    addAnchorText(doc, QStringLiteral("port"), QStringLiteral("Batt_MON"), Vec2d{0, 0},
                  QStringLiteral("30,0"));
    const sch::Netlist nl = sch::buildNetlist(doc);
    REQUIRE(nl.nets.size() == 1);
    CHECK(nl.nets[0].name == QLatin1String("Batt_MON"));
    CHECK(nl.nets[0].pins.size() == 1);
    CHECK(nl.orphans.empty());
}

TEST_CASE("NETLIST: an unconnected pin is an orphan, not a net", "[netlist]")
{
    Document doc;
    OpenTx tx(doc);
    addPin(doc, Vec2d{0, 0}, Vec2d{5, 0}, QStringLiteral("U1"), QStringLiteral("9"),
           QStringLiteral("NC"));
    const sch::Netlist nl = sch::buildNetlist(doc);
    REQUIRE(nl.nets.empty());
    REQUIRE(nl.orphans.size() == 1);
    CHECK(nl.orphans[0].designator == QLatin1String("U1"));
    CHECK(nl.orphans[0].pin == QLatin1String("9"));
    CHECK(nl.orphans[0].tip.x == Catch::Approx(5.0));

    // A pin that only meets itself through a wire keeps its own net.
    addWire(doc, {Vec2d{5, 0}, Vec2d{5, 10}});
    const sch::Netlist withWire = sch::buildNetlist(doc);
    REQUIRE(withWire.orphans.empty());
    REQUIRE(withWire.nets.size() == 1);
    CHECK(withWire.nets[0].kind == QLatin1String("auto"));
}

TEST_CASE("NETLIST: the BOM groups by value, footprint and library part", "[netlist]")
{
    Document doc;
    OpenTx tx(doc);
    addPin(doc, Vec2d{0, 0}, Vec2d{5, 0}, QStringLiteral("R1"), QStringLiteral("1"));
    addPin(doc, Vec2d{10, 0}, Vec2d{15, 0}, QStringLiteral("R2"), QStringLiteral("1"));
    addPin(doc, Vec2d{20, 0}, Vec2d{25, 0}, QStringLiteral("C1"), QStringLiteral("1"));
    addWire(doc, {Vec2d{5, 0}, Vec2d{10, 0}});
    addWire(doc, {Vec2d{15, 0}, Vec2d{20, 0}});

    // Two different parts sharing value "10k" must stay two BOM lines.
    for (const EntityId id : doc.drawOrder()) {
        Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString ref = e->extra().value(QStringLiteral("sch.comp")).toString();
        if (ref == QLatin1String("C1")) {
            e->setExtraValue(QStringLiteral("sch.compref"), QStringLiteral("CAP"));
            e->setExtraValue(QStringLiteral("sch.compvalue"), QStringLiteral("10k"));
            e->setExtraValue(QStringLiteral("sch.compfp"), QStringLiteral("0603"));
        }
    }

    const sch::Netlist nl = sch::buildNetlist(doc);
    REQUIRE(nl.components.size() == 3);
    REQUIRE(nl.bom.size() == 2);
    // Sorted by value ("10k" both), then footprint (empty before "0603"): the
    // resistors come first, the capacitor second — same value, different part.
    CHECK(nl.bom[0].qty == 2);
    CHECK(nl.bom[0].libref == QLatin1String("R"));
    CHECK(nl.bom[0].refs == QStringList{QStringLiteral("R1"), QStringLiteral("R2")});
    CHECK(nl.bom[1].libref == QLatin1String("CAP"));
    CHECK(nl.bom[1].refs == QStringList{QStringLiteral("C1")});
    // JSON twin carries the same lines.
    const QJsonObject json = sch::netlistToJson(nl);
    CHECK(json.value(QStringLiteral("bom")).toArray().size() == 2);
    CHECK(json.value(QStringLiteral("stats")).toObject()
              .value(QStringLiteral("components")).toInt() == 3);
}

TEST_CASE("NETLIST: a document without schematic tags is reported, not invented", "[netlist]")
{
    Document doc;
    OpenTx tx(doc);
    addWire(doc, {Vec2d{0, 0}, Vec2d{10, 0}}); // a plain polyline, no role
    auto plain = std::make_unique<PolylineEntity>(
        std::vector<PolyVertex>{PolyVertex{Vec2d{0, 0}, 0.0}, PolyVertex{Vec2d{5, 5}, 0.0}},
        false);
    doc.addEntity(std::move(plain));
    const sch::Netlist nl = sch::buildNetlist(doc);
    // The tagged wire is a conductor but carries no pin: nothing to report.
    CHECK(nl.stats.wires == 1);
    CHECK(nl.stats.pins == 0);
    CHECK(nl.nets.empty());
    CHECK(nl.components.empty());
    REQUIRE_FALSE(nl.warnings.isEmpty());
}

// Real Altium sheet (SKIP when the reference is not linked on this machine).
TEST_CASE("NETLIST: S5M0PCBA1 — 172 pins, one entry each, GND is a real net", "[netlist]")
{
    const QString path = QStringLiteral("/home/lex/computer/sch-ref/S5M0PCBA1.SchDoc");
    if (!QFileInfo::exists(path)) {
        WARN("no Altium reference sheet — SKIP");
        return;
    }
    const SchDocImportResult imp = importSchDoc(path); // NOLINT: import once, tag everything
    REQUIRE(imp.ok);
    const sch::Netlist nl = sch::buildNetlist(*imp.document);

    CHECK(nl.stats.pins == 172);
    // Every pin knows the component that owns it (OWNERINDEX tree, S2).
    CHECK(nl.stats.pinsWithComponent == 172);
    // One designator is used twice in the source sheet (C118): 44 records,
    // 43 netlist entries — the importer says so instead of hiding it.
    CHECK(nl.stats.components == 43);
    CHECK(nl.components.size() == 43);

    // Every pin is accounted for exactly once: in a net or in the orphan list.
    size_t inNets = 0;
    for (const sch::NetEntry& n : nl.nets)
        inNets += n.pins.size();
    CHECK(int(inNets + nl.orphans.size()) == nl.stats.pins);

    // The names come from the sheet's power ports and hierarchical ports.
    const sch::NetEntry* gnd = netOf(nl, QStringLiteral("GND"));
    REQUIRE(gnd != nullptr);
    CHECK(gnd->kind == QLatin1String("power"));
    CHECK(gnd->pins.size() >= 3); // proof for the card: a net with 3+ pins
    CHECK(netOf(nl, QStringLiteral("+3V3_reg")) != nullptr);
    CHECK(netOf(nl, QStringLiteral("PIC_I2C_SCL")) != nullptr);
    CHECK(netOf(nl, QStringLiteral("Batt_MON")) != nullptr);

    // The mounting holes are single-pin parts with nothing attached: orphans,
    // not nets. A netlist that invented a net for each would be wrong.
    int mhOrphans = 0;
    for (const sch::OrphanPin& o : nl.orphans)
        mhOrphans += o.designator.startsWith(QLatin1String("MH")) ? 1 : 0;
    CHECK(mhOrphans == 6);
}
