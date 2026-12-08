#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <Bnd_Box.hxx>
#include <GProp_GProps.hxx>

#include "cmd/CommandProcessor.h"
#include "solid/SolidEntity.h"

using namespace viki;
using Catch::Approx;

namespace {

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};

    Rig() { registerBuiltinCommands(processor); }

    bool run(const QString& line) { return processor.submit(line, true).ok; }

    // A NAMED refusal is a real error (Step::refused); an ordinary cancelled
    // command leaves ctx.messages() empty and gets diagnosed by strict guard.
    QString messages()
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out.push_back(m);
        ctx.clearMessages();
        return out.join(QStringLiteral(" | "));
    }

    int solids() const
    {
        int n = 0;
        for (const EntityId id : doc.drawOrder())
            if (dynamic_cast<const SolidEntity*>(doc.entity(id)))
                ++n;
        return n;
    }

    const SolidEntity* solid() const
    {
        for (const EntityId id : doc.drawOrder())
            if (const auto* s = dynamic_cast<const SolidEntity*>(doc.entity(id)))
                return s;
        return nullptr;
    }
};

double volumeOf(const TopoDS_Shape& shape)
{
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props);
    return props.Mass();
}

} // namespace

TEST_CASE("SOLID-UX1: EXTRUDE from a finished sketch needs no entity ids",
          "[solid][ux1]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("WORKPLANE XZ")));
    REQUIRE(rig.run(QStringLiteral("SKETCH NEW Front-1")));
    REQUIRE(rig.run(QStringLiteral("RECT 0,0 40,30")));
    REQUIRE(rig.run(QStringLiteral("SKETCH CLOSE")));
    REQUIRE(rig.doc.activeSketch() == 0); // the GUI's ✓ Finish sketch state

    const auto r = rig.processor.submit(QStringLiteral("EXTRUDE 25"), true);
    const QString msg = rig.messages();
    REQUIRE(r.ok);
    REQUIRE(rig.solids() == 1);
    CHECK(msg.contains(QStringLiteral("solid")));

    // XZ maps sketch u->X, v->Z and extrudes along -Y: 40 x 30 x 25.
    const SolidEntity* s = rig.solid();
    REQUIRE(s);
    CHECK(volumeOf(s->shape()) == Approx(30000.0).epsilon(1e-6));
    Bnd_Box box;
    BRepBndLib::Add(s->shape(), box);
    double xmin, ymin, zmin, xmax, ymax, zmax;
    box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
    CHECK(xmin == Approx(0.0).margin(1e-6));
    CHECK(xmax == Approx(40.0).margin(1e-6));
    CHECK(ymin == Approx(-25.0).margin(1e-6));
    CHECK(ymax == Approx(0.0).margin(1e-6));
    CHECK(zmin == Approx(0.0).margin(1e-6));
    CHECK(zmax == Approx(30.0).margin(1e-6));
    // The sketch is a reusable reference: its profile survives.
    CHECK(rig.doc.entityCount() == 2);
}

TEST_CASE("SOLID-UX1: an OPEN sketch also supplies its profile", "[solid][ux1]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SKETCH NEW ouvert")));
    REQUIRE(rig.run(QStringLiteral("CIRCLE 0,0 10")));
    REQUIRE(rig.doc.activeSketch() != 0);

    REQUIRE(rig.processor.submit(QStringLiteral("EXTRUDE 5"), true).ok);
    REQUIRE(rig.solids() == 1);
    CHECK(volumeOf(rig.solid()->shape()) == Approx(M_PI * 100.0 * 5.0).epsilon(1e-4));
}

TEST_CASE("SOLID-UX1: no sketch is a NAMED refusal", "[solid][ux1]")
{
    Rig rig;
    const auto refused = rig.processor.submit(QStringLiteral("EXTRUDE 25"), true);
    CHECK_FALSE(refused.ok);
    const QString msg = refused.error;
    CHECK(rig.solids() == 0);
    CHECK(msg.contains(QStringLiteral("EXTRUDE refused")));
    CHECK(msg.contains(QStringLiteral("no sketch")));
    CHECK(msg.contains(QStringLiteral("Solids")));
}

TEST_CASE("SOLID-UX1: an unclosed sketch profile is a NAMED refusal",
          "[solid][ux1]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SKETCH NEW ouvert")));
    REQUIRE(rig.run(QStringLiteral("LINE 0,0 20,0")));
    REQUIRE(rig.run(QStringLiteral("SKETCH CLOSE")));

    const auto refused = rig.processor.submit(QStringLiteral("EXTRUDE 25"), true);
    CHECK_FALSE(refused.ok);
    const QString msg = refused.error;
    CHECK(rig.solids() == 0);
    CHECK(msg.contains(QStringLiteral("EXTRUDE refused")));
    CHECK(msg.contains(QStringLiteral("ouvert")));
    CHECK(msg.contains(QStringLiteral("not closed")));
}

TEST_CASE("SOLID-UX1: explicit profile ids keep the legacy contract",
          "[solid][ux1]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("RECT 0,0 10,10")));
    REQUIRE(rig.run(QStringLiteral("EXTRUDE 4 1")));
    REQUIRE(rig.solids() == 1);
    CHECK(volumeOf(rig.solid()->shape()) == Approx(400.0).epsilon(1e-6));
    CHECK(rig.doc.entityCount() == 1); // untagged profile consumed
}
