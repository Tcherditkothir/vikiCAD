#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include "cmd/CommandProcessor.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "sch/Netlist.h"
#include "sch/SymbolLib.h"

// S3.1 — symbols and their library.
//
// A symbol is a BlockDef stored in a .vkd of the library folder; a pin is a
// PolylineEntity OF THAT BLOCK carrying its data in extra() (number, name,
// electrical role, direction, length), drawn from the pin LOCATION to the
// electrical tip. Nothing below inspects the drawing to guess connectivity: the
// netlist flattens the block through its insert transform and reads the tags,
// which is exactly what it does for the Altium importer's pins (S2).
//
// Measured facts locked here:
//  * the shipped library resolves the five S5M0 symbols with their prefixes;
//  * R's pins obey tip = LOCATION + direction × length (2.54 mm stubs);
//  * SYMBOL inserts, auto-numbers the designator, saves and reopens;
//  * rotation and mirror move the tips exactly as the renderer moves the block;
//  * a wire between two symbols produces ONE net naming both designator.pin;
//  * an ordinary block (no `sch.role="pin"`) is NOT treated as a part.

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

const sch::SymbolPin* pinByNumber(const std::vector<sch::SymbolPin>& pins, const QString& n)
{
    for (const sch::SymbolPin& p : pins)
        if (p.number == n)
            return &p;
    return nullptr;
}

} // namespace

TEST_CASE("symbol: the shipped library resolves the five S5M0 symbols")
{
    const sch::SymbolLibrary lib = sch::scanSymbolLibrary();
    REQUIRE(lib.entries.size() >= 5);

    const QStringList wanted{"R", "C", "LED", "REG3", "CONN2"};
    for (const QString& name : wanted) {
        const sch::SymbolEntry* e = sch::findSymbol(lib, name);
        INFO("missing symbol: " << name.toStdString());
        REQUIRE(e != nullptr);
        REQUIRE_FALSE(e->file.isEmpty());
        REQUIRE(QFile::exists(e->file));
    }
    // Prefixes come from the block's own DESIGNATOR attdef — no side table.
    CHECK(sch::findSymbol(lib, QStringLiteral("R"))->prefix == QLatin1String("R"));
    CHECK(sch::findSymbol(lib, QStringLiteral("LED"))->prefix == QLatin1String("D"));
    CHECK(sch::findSymbol(lib, QStringLiteral("REG3"))->prefix == QLatin1String("U"));
    CHECK(sch::findSymbol(lib, QStringLiteral("CONN2"))->prefix == QLatin1String("J"));
}

TEST_CASE("symbol: R carries two passive pins obeying tip = location + dir x length")
{
    const sch::SymbolLibrary lib = sch::scanSymbolLibrary();
    const sch::SymbolEntry* e = sch::findSymbol(lib, QStringLiteral("R"));
    REQUIRE(e != nullptr);
    const sch::SymbolDefinition def = sch::loadSymbol(*e);
    REQUIRE(def.ok);
    INFO(def.error.toStdString());
    REQUIRE(def.pins.size() == 2);

    const sch::SymbolPin* p1 = pinByNumber(def.pins, QStringLiteral("1"));
    const sch::SymbolPin* p2 = pinByNumber(def.pins, QStringLiteral("2"));
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);
    CHECK(p1->role == sch::PinRole::Passive);
    CHECK(p1->location.x == Approx(0.0).margin(1e-9));
    CHECK(p1->location.y == Approx(0.0).margin(1e-9));
    CHECK(p1->direction == Approx(180.0).margin(1e-9));
    CHECK(p1->length == Approx(2.54).margin(1e-9));
    CHECK(p1->tip().x == Approx(-2.54).margin(1e-9)); // the electrical end
    CHECK(p1->tip().y == Approx(0.0).margin(1e-9));
    CHECK(p2->tip().x == Approx(7.62).margin(1e-9));
    CHECK(p2->location.x == Approx(5.08).margin(1e-9));
}

TEST_CASE("symbol: SYMBOL inserts a block reference and NETLIST sees its pins")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    CHECK(rig.doc.entityCount() == 1); // the reference only: the pins live in the block
    CHECK(rig.doc.blockByName(QStringLiteral("R")) != nullptr);

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.stats.symbols == 1);
    CHECK(nl.stats.symbolPins == 2);
    CHECK(nl.stats.pins == 2);
    CHECK(nl.stats.components == 1);
    REQUIRE(nl.components.size() == 1);
    CHECK(nl.components.front().designator == QLatin1String("R1"));
    CHECK(nl.components.front().value == QLatin1String("10k"));
    CHECK(nl.components.front().pins == 2);
    CHECK(nl.orphans.size() == 2); // both pins float, nothing is wired yet

    // The insert message states the electrical tips: the same numbers the
    // netlist geometry uses.
    const QString text = rig.joinedMessages();
    CHECK(text.contains(QLatin1String("designator=R1")));
    CHECK(text.contains(QLatin1String("role=passive tip=(17.460,20.000)")));
    CHECK(text.contains(QLatin1String("role=passive tip=(27.620,20.000)")));
}

TEST_CASE("symbol: the designator auto-numbers per prefix and honours an explicit one")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 0,0")).ok);   // bare: library defaults
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,0")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 40,0 0 NONE R7")).ok); // explicit wins
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 60,0")).ok);         // its own prefix

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    QStringList designators;
    for (const sch::ComponentRec& c : nl.components)
        designators << c.designator;
    designators.sort();
    CHECK(designators == QStringList{"C1", "R1", "R2", "R7"});
    // The bare form takes the library value, not an empty string.
    for (const sch::ComponentRec& c : nl.components)
        if (c.designator == QLatin1String("R1"))
            CHECK(c.value == QLatin1String("10k"));
}

TEST_CASE("symbol: rotation and mirror move the electrical tips")
{
    Rig rig;
    // REG3 VIN pin: location (0, 3.81), direction 180°, length 2.54 → tip (-2.54, 3.81).
    REQUIRE(rig.run(QStringLiteral("SYMBOL REG3 100,100 0 X U1")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL REG3 100,60 90 BOTH U2")).ok);

    const sch::SymbolLibrary lib = sch::scanSymbolLibrary();
    const sch::SymbolDefinition def = sch::loadSymbol(*sch::findSymbol(lib, QStringLiteral("REG3")));
    REQUIRE(def.ok);
    const sch::SymbolPin* vin = pinByNumber(def.pins, QStringLiteral("1"));
    REQUIRE(vin != nullptr);
    CHECK(vin->role == sch::PinRole::Input);

    // Expected tips, computed by hand from the block data:
    // U1: mirror X (negate y). VIN (-2.54, 3.81) → (97.46, 96.19)
    //     GND (3.81, -2.54) → (103.81, 102.54) ; VOUT (10.16, 3.81) → (110.16, 96.19)
    // U2: mirror both, then rotate 90°. VIN (-2.54, 3.81) → (2.54, -3.81) → (3.81, 2.54)
    //     → +(100, 60) = (103.81, 62.54)
    const sch::SymbolPlacement u1{QStringLiteral("REG3"), Vec2d{100, 100}, 0.0,
                                  QStringLiteral("X"), QStringLiteral("U1"), {}};
    const Xform2d x1 = sch::placementXform(u1, def.basePoint);
    const Vec2d t1 = x1.apply(vin->tip());
    CHECK(t1.x == Approx(97.46).margin(1e-9));
    CHECK(t1.y == Approx(96.19).margin(1e-9));

    const sch::SymbolPlacement u2{QStringLiteral("REG3"), Vec2d{100, 60}, 90.0,
                                  QStringLiteral("BOTH"), QStringLiteral("U2"), {}};
    const Xform2d x2 = sch::placementXform(u2, def.basePoint);
    const Vec2d t2 = x2.apply(vin->tip());
    CHECK(t2.x == Approx(103.81).margin(1e-9));
    CHECK(t2.y == Approx(62.54).margin(1e-9));

    // The command reports the same computed tips, so a headless reader never has
    // to redo the transform to know where to wire.
    const QString text = rig.joinedMessages();
    CHECK(text.contains(QLatin1String("role=input tip=(97.460,96.190)")));
    CHECK(text.contains(QLatin1String("role=input tip=(103.810,62.540)")));
}

TEST_CASE("symbol: a wire between two symbols yields one net with both designator.pin")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 20,20 0 NONE R1 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 60,20 180 NONE R2 4k7")).ok);
    // R1 pin 2 tip = 27.62 ; R2 (turned 180°) pin 2 tip = 60 − 7.62 = 52.38.
    REQUIRE(rig.run(QStringLiteral("WIRE 27.62,20 52.38,20")).ok);

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.stats.wires == 1);
    REQUIRE(nl.nets.size() == 1);
    const sch::NetEntry& net = nl.nets.front();
    REQUIRE(net.pins.size() == 2);
    CHECK(net.pins[0].designator == QLatin1String("R1"));
    CHECK(net.pins[0].pin == QLatin1String("2"));
    CHECK(net.pins[1].designator == QLatin1String("R2"));
    CHECK(net.pins[1].pin == QLatin1String("2"));
    CHECK(nl.orphans.size() == 2); // pin 1 of each stays floating

    // The text form is the machine-readable proof the card asks for.
    const QString text = sch::netlistToText(nl);
    CHECK(text.contains(QLatin1String("net NetC1 kind=auto pins=2: R1-2 R2-2")));
    CHECK(text.contains(QLatin1String("symbols: blocks=2 pins=4")));
}

TEST_CASE("symbol: SYMBLIB lists the library, names one symbol and its pins")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBLIB")).ok);
    const QString list = rig.joinedMessages();
    CHECK(list.contains(QLatin1String("symbol library:")));
    CHECK(list.contains(QLatin1String("symbol R ")));
    CHECK(list.contains(QLatin1String("prefix=R")));

    rig.ctx.clearOverlay();
    const size_t before = rig.ctx.messages().size();
    REQUIRE(rig.run(QStringLiteral("SYMBLIB R")).ok);
    QString info;
    const auto& msgs = rig.ctx.messages();
    for (size_t i = before; i < msgs.size(); ++i)
        info += msgs[i] + QLatin1Char('\n');
    CHECK(info.contains(QStringLiteral("symbol R —")));
    CHECK(info.contains(QLatin1String("pin 1 name=\"\" role=passive")));
    CHECK(info.contains(QLatin1String("tip=(-2.540,0.000)")));
}

TEST_CASE("symbol: SYMBLIB JSON exposes pins with their role and computed tip")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBLIB JSON REG3")).ok);
    const auto& msgs = rig.ctx.messages();
    REQUIRE(!msgs.empty());
    QJsonParseError err{};
    const QJsonDocument jd = QJsonDocument::fromJson(msgs.back().toUtf8(), &err);
    REQUIRE(err.error == QJsonParseError::NoError);
    const QJsonObject sym = jd.object().value(QStringLiteral("symbol")).toObject();
    CHECK(sym.value(QStringLiteral("name")).toString() == QLatin1String("REG3"));
    const QJsonArray pins = sym.value(QStringLiteral("pins")).toArray();
    REQUIRE(pins.size() == 3);
    const QJsonObject p0 = pins.at(0).toObject();
    CHECK(p0.value(QStringLiteral("number")).toString() == QLatin1String("1"));
    CHECK(p0.value(QStringLiteral("name")).toString() == QLatin1String("VIN"));
    CHECK(p0.value(QStringLiteral("role")).toString() == QLatin1String("input"));
    const QJsonArray tip = p0.value(QStringLiteral("tip")).toArray();
    REQUIRE(tip.size() == 2);
    CHECK(tip.at(0).toDouble() == Approx(-2.54).margin(1e-9));
    CHECK(tip.at(1).toDouble() == Approx(3.81).margin(1e-9));
}

TEST_CASE("symbol: an unknown name is refused and inserts nothing")
{
    Rig rig;
    const CommandProcessor::Result r = rig.run(QStringLiteral("SYMBOL NOSUCHPART 0,0"));
    (void)r; // the command explains itself, then cancels: the message is the verdict
    const QString text = rig.joinedMessages();
    CHECK(text.contains(QLatin1String("no symbol 'NOSUCHPART'")));
    CHECK(rig.doc.entityCount() == 0);
    CHECK(rig.doc.blocks().empty());
}

TEST_CASE("symbol: an inserted symbol survives save and reopen")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QStringLiteral("sym.vkd"));

    {
        Rig rig;
        REQUIRE(rig.run(QStringLiteral("SYMBOL C 40,20 0 NONE C9 220n")).ok);
        REQUIRE(rig.run(QStringLiteral("WIRE 40,20 30,20")).ok);
        QString error;
        REQUIRE(NativeStore::save(rig.doc, path, error));
    }
    QString error;
    std::unique_ptr<Document> reopened = NativeStore::load(path, error);
    REQUIRE(reopened != nullptr);
    REQUIRE(reopened->blockByName(QStringLiteral("C")) != nullptr);

    const sch::Netlist nl = sch::buildNetlist(*reopened);
    CHECK(nl.stats.symbols == 1);
    CHECK(nl.stats.symbolPins == 2);
    REQUIRE(nl.components.size() == 1);
    CHECK(nl.components.front().designator == QLatin1String("C9"));
    CHECK(nl.components.front().value == QLatin1String("220n"));
    // pin 1 tip sits on the wire's end → it IS connected, so it is not an orphan.
    CHECK(nl.orphans.size() == 1);
    CHECK(nl.orphans.front().pin == QLatin1String("2"));
}

TEST_CASE("symbol: an ordinary block without typed pins is not treated as a part")
{
    Rig rig;
    BlockDef* def = rig.doc.createBlock(QStringLiteral("FRAME"), Vec2d{0, 0});
    def->entities.push_back(std::make_unique<PolylineEntity>(
        std::vector<PolyVertex>{PolyVertex{Vec2d{0, 0}, 0.0}, PolyVertex{Vec2d{10, 10}, 0.0}},
        false));

    auto ins = std::make_unique<InsertEntity>();
    ins->blockName = QStringLiteral("FRAME");
    ins->position = Vec2d{5, 5};
    rig.doc.beginTransaction(QStringLiteral("insert"));
    rig.doc.addEntity(std::move(ins));
    rig.doc.commitTransaction();

    const sch::Netlist nl = sch::buildNetlist(rig.doc);
    CHECK(nl.stats.symbols == 0);
    CHECK(nl.stats.symbolPins == 0);
    CHECK(nl.stats.pins == 0);
}

TEST_CASE("symbol: pin roles round-trip through their names")
{
    using sch::PinRole;
    for (const auto& [name, role] :
         std::vector<std::pair<QString, PinRole>>{{QStringLiteral("input"), PinRole::Input},
                                                  {QStringLiteral("output"), PinRole::Output},
                                                  {QStringLiteral("bidir"), PinRole::Bidir},
                                                  {QStringLiteral("tri-state"), PinRole::TriState},
                                                  {QStringLiteral("passive"), PinRole::Passive},
                                                  {QStringLiteral("power"), PinRole::Power}}) {
        PinRole parsed = PinRole::Passive;
        REQUIRE(sch::pinRoleFromName(name, &parsed));
        CHECK(parsed == role);
        CHECK(sch::pinRoleName(parsed) == QString(name).replace(QLatin1String("tri-state"),
                                                               QLatin1String("tristate")));
    }
    PinRole unused = PinRole::Passive;
    CHECK_FALSE(sch::pinRoleFromName(QStringLiteral("banana"), &unused));
}

TEST_CASE("symbol: designator text stays upright on a turned or mirrored insert")
{
    // A symbol turned 180 degrees must not print its refdes upside down. The
    // attribute anchor follows the insert; the glyph angle is normalised.
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 60,20 180 X R2 4k7")).ok);

    RenderContext rc;
    rc.doc = &rig.doc;
    PrimitiveList prims;
    for (const EntityId id : rig.doc.drawOrder())
        if (const Entity* e = rig.doc.entity(id))
            e->buildPrimitives(rc, prims);

    REQUIRE_FALSE(prims.texts.empty());
    bool sawRefdes = false;
    for (const TextPrimitive& t : prims.texts) {
        CHECK(std::fabs(t.rotation) <= M_PI / 2.0 + 1e-9); // never upside down
        if (t.text == QLatin1String("R2"))
            sawRefdes = true;
    }
    CHECK(sawRefdes);
}
