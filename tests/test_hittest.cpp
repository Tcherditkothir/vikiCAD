#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "render/HitTest.h"

// Picking is the gesture's floor: what the pointer touches decides what the
// selection, the net highlight and the cross-navigation act on. Two rules are
// measured here, both found on the real S5M0 boards (E5):
//   * a CAD circle or rectangle is picked by its OUTLINE — clicking in the middle
//     of an empty circle selects nothing, which is what a draughtsman expects;
//   * a BOARD copper flash (pcb.role = pad/fill/region) is picked from its
//     INTERIOR too, and a pad beats anything it ties with — a 1.5 mm pad could
//     not be clicked at all at the fitted zoom (6 px = 0.69 mm tolerance), and a
//     net-less track crossing the pad centre won the tie.

using namespace viki;
using Catch::Approx;

namespace {

EntityId addPadDisc(Document& doc, const Vec2d& c, double r)
{
    auto e = std::make_unique<CircleEntity>(c, r);
    e->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    e->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("C1"));
    e->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("V_batt"));
    return doc.addEntity(std::move(e));
}

EntityId addPadRect(Document& doc, const Vec2d& min, const Vec2d& max)
{
    std::vector<PolyVertex> verts{PolyVertex{min, 0.0},
                                  PolyVertex{Vec2d{max.x, min.y}, 0.0},
                                  PolyVertex{max, 0.0},
                                  PolyVertex{Vec2d{min.x, max.y}, 0.0}};
    auto e = std::make_unique<PolylineEntity>(std::move(verts), true);
    e->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    e->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("C2"));
    e->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("GND"));
    return doc.addEntity(std::move(e));
}

} // namespace

TEST_CASE("pick: a CAD circle is touched on its rim, not in its hollow", "[hittest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("cad"));
    const EntityId circle = doc.addEntity(std::make_unique<CircleEntity>(Vec2d{0, 0}, 1.0));
    doc.commitTransaction();

    // 0.01 mm from the rim, inside the 0.2 mm tolerance.
    CHECK(hittest::pick(doc, Vec2d{0.99, 0.0}, 0.2) == circle);
    // The centre is 1 mm from the rim: untouched, like in any CAD.
    CHECK(hittest::pick(doc, Vec2d{0, 0}, 0.2) == kInvalidEntityId);
}

TEST_CASE("pick: a board pad is touched anywhere in its copper", "[hittest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    const EntityId disc = addPadDisc(doc, Vec2d{0, 0}, 0.75);
    const EntityId rect = addPadRect(doc, Vec2d{10, 0}, Vec2d{12, 1});
    doc.commitTransaction();

    // A 1.5 mm pad, a 0.2 mm tolerance: only the interior can answer.
    CHECK(hittest::pick(doc, Vec2d{0, 0}, 0.2) == disc);
    CHECK(hittest::pick(doc, Vec2d{0.7, 0}, 0.2) == disc);
    // The rectangle's middle is copper too (a PolylineEntity closes by repeating
    // its first vertex, so the ring is recognised).
    CHECK(hittest::pick(doc, Vec2d{11.0, 0.5}, 0.2) == rect);
    // Outside is still nothing.
    CHECK(hittest::pick(doc, Vec2d{0, 3.0}, 0.2) == kInvalidEntityId);
}

TEST_CASE("pick: a pad beats a net-less track passing through it", "[hittest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    const EntityId pad = addPadDisc(doc, Vec2d{0, 0}, 0.75);
    // A track drawn LATER (so it would win a plain "later wins the tie" rule) and
    // carrying no net — exactly the S5M0PCBA1 case that made "click the pad, light
    // the net" light nothing.
    auto track = std::make_unique<LineEntity>(Vec2d{-5, 0}, Vec2d{5, 0});
    track->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    const EntityId line = doc.addEntity(std::move(track));
    doc.commitTransaction();

    CHECK(hittest::pick(doc, Vec2d{0, 0}, 0.2) == pad);
    // Away from the pad the track is still what the pointer touches.
    CHECK(hittest::pick(doc, Vec2d{3, 0}, 0.2) == line);
}
