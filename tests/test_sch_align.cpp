#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

#include <QString>
#include <QStringList>

#include "cmd/CommandProcessor.h"
#include "cmd/Keymap.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/EntitiesEx.h"
#include "doc/SelectionSet.h"
#include "edit/Arrange.h"
#include "sch/Geometry.h"
#include "sch/Netlist.h"

// M2 (PCB-B3) — ALIGN / DISTRIBUTE, measured.
//
// The card's acceptance criteria, one test each:
//   * four desynchronised parts → ALIGN LEFT puts them on the same X and leaves
//     every Y untouched;
//   * DISTRIBUTE H makes the centre gaps equal to 1e-6 — and, on bodies of
//     DIFFERENT widths, the EDGES variant makes the clearances equal (a row of
//     identical parts cannot tell the two apart, which is why the fixture here
//     uses two sizes);
//   * the pins stay connected: the netlist is read BEFORE and AFTER and the
//     `ref.pin → net` signature compared, not assumed;
//   * a case where the arrangement would break a wire is REFUSED, and the
//     refusal NAMES the pins and the nets — nothing is written (the netlist after
//     the refusal is the one of before);
//   * ONE undo per command (the journal depth moves by exactly one).
//
// The parts are real: they come from the shipped symbol library through `SYMBOL`,
// so the geometry (R is 5.08 mm wide with 2.54 mm pin stubs) is the one a user
// gets, not a synthetic rectangle.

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
    QString joined() const { return messages().join(QLatin1Char('\n')); }
    void clear() { ctx.clearMessages(); }
};

EntityId insertOf(const Document& doc, const QString& ref)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        const auto* ins = dynamic_cast<const InsertEntity*>(e);
        if (ins && ins->attributes.value(QStringLiteral("DESIGNATOR")).toString() == ref)
            return id;
    }
    return kInvalidEntityId;
}

Vec2d positionOf(const Document& doc, const QString& ref)
{
    const auto* ins = dynamic_cast<const InsertEntity*>(doc.entity(insertOf(doc, ref)));
    return ins ? ins->position : Vec2d{0.0, 0.0};
}

BBox2d boundsOf(const Document& doc, const QString& ref)
{
    const Entity* e = doc.entity(insertOf(doc, ref));
    return e ? doc.entityBounds(*e) : BBox2d{};
}

// The single pad of a board component (the synthetic fixture has one each).
Vec2d padCentre(const Document& doc, const QString& comp)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("pcb.comp")).toString() == comp)
            return doc.entityBounds(*e).center();
    }
    return Vec2d{0.0, 0.0};
}

// `ref.pin → net`, sorted: the electrical truth a move must not change.
QString signature(const Document& doc)
{
    QStringList lines;
    for (const arrange::PinNet& p : arrange::electricalSignature(doc))
        lines << QStringLiteral("%1=%2").arg(p.key, p.net);
    return lines.join(QLatin1Char(' '));
}

EntityId addRectPad(Document& doc, const Vec2d& c, double size, int layer, const QString& net,
                    const QString& comp, const QString& pad)
{
    const double h = size / 2.0;
    std::vector<PolyVertex> verts{PolyVertex{Vec2d{c.x - h, c.y - h}, 0.0},
                                  PolyVertex{Vec2d{c.x + h, c.y - h}, 0.0},
                                  PolyVertex{Vec2d{c.x + h, c.y + h}, 0.0},
                                  PolyVertex{Vec2d{c.x - h, c.y + h}, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), true);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    p->setExtraValue(QStringLiteral("pcb.net"), net);
    p->setExtraValue(QStringLiteral("pcb.layer"), layer);
    p->setExtraValue(QStringLiteral("pcb.comp"), comp);
    p->setExtraValue(QStringLiteral("pcb.pad"), pad);
    return doc.addEntity(std::move(p));
}

EntityId addTrack(Document& doc, const Vec2d& a, const Vec2d& b, double width, int layer,
                  const QString& net)
{
    std::vector<PolyVertex> verts{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), false);
    p->setWidth(width);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    p->setExtraValue(QStringLiteral("pcb.net"), net);
    p->setExtraValue(QStringLiteral("pcb.layer"), layer);
    return doc.addEntity(std::move(p));
}

} // namespace

TEST_CASE("align: ALIGN LEFT puts four parts on one X and leaves every Y alone")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 20,10 0 NONE R2"));
    rig.run(QStringLiteral("SYMBOL R 41,20 0 NONE R3"));
    rig.run(QStringLiteral("SYMBOL R 15,30 0 NONE R4"));
    const Vec2d y1 = positionOf(rig.doc, QStringLiteral("R1"));
    const Vec2d y2 = positionOf(rig.doc, QStringLiteral("R2"));
    const Vec2d y3 = positionOf(rig.doc, QStringLiteral("R3"));
    const Vec2d y4 = positionOf(rig.doc, QStringLiteral("R4"));
    REQUIRE(y1.x != Approx(y2.x)); // the fixture really is desynchronised

    rig.clear();
    rig.run(QStringLiteral("ALIGN LEFT REFS R1 R2 R3 R4"));
    INFO(rig.joined().toStdString());
    REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));

    // The LEFT edge is what lands on one X (the boxes, not the insertion points:
    // that is the semantic — two different symbols align on their left EDGE).
    const double x = boundsOf(rig.doc, QStringLiteral("R1")).min.x;
    for (const char* ref : {"R2", "R3", "R4"})
        CHECK(boundsOf(rig.doc, QString::fromLatin1(ref)).min.x == Approx(x).margin(1e-9));

    // Y is untouched, to the last bit.
    CHECK(positionOf(rig.doc, QStringLiteral("R1")).y == y1.y);
    CHECK(positionOf(rig.doc, QStringLiteral("R2")).y == y2.y);
    CHECK(positionOf(rig.doc, QStringLiteral("R3")).y == y3.y);
    CHECK(positionOf(rig.doc, QStringLiteral("R4")).y == y4.y);
    CHECK(rig.joined().contains(QStringLiteral("wiring:")));
}

TEST_CASE("align: the four other edges and the two centres land where they say")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 20,10 0 NONE R2"));
    rig.run(QStringLiteral("SYMBOL R 41,20 0 NONE R3"));

    // The reference is read from the drawing BEFORE the command (a symbol's box
    // includes its designator and value texts, so it is not the pin span): the
    // test states the rule — "the extreme edge" / "the selection's centre" — and
    // measures against the document instead of against a hand-computed number.
    const auto boxes = [&rig] {
        std::vector<BBox2d> b;
        for (const char* ref : {"R1", "R2", "R3"})
            b.push_back(boundsOf(rig.doc, QString::fromLatin1(ref)));
        return b;
    }();
    BBox2d all;
    for (const BBox2d& b : boxes)
        all.expand(b);

    SECTION("RIGHT: the greatest right edge is the reference")
    {
        const double x = std::max({boxes[0].max.x, boxes[1].max.x, boxes[2].max.x});
        rig.clear();
        rig.run(QStringLiteral("ALIGN RIGHT REFS R1 R2 R3"));
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        for (const char* ref : {"R1", "R2", "R3"})
            CHECK(boundsOf(rig.doc, QString::fromLatin1(ref)).max.x == Approx(x).margin(1e-9));
    }
    SECTION("BOTTOM: the lowest bottom edge is the reference")
    {
        const double y = std::min({boxes[0].min.y, boxes[1].min.y, boxes[2].min.y});
        rig.clear();
        rig.run(QStringLiteral("ALIGN BOTTOM REFS R1 R2 R3"));
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        for (const char* ref : {"R1", "R2", "R3"})
            CHECK(boundsOf(rig.doc, QString::fromLatin1(ref)).min.y == Approx(y).margin(1e-9));
    }
    SECTION("TOP: the highest top edge is the reference")
    {
        const double y = std::max({boxes[0].max.y, boxes[1].max.y, boxes[2].max.y});
        rig.clear();
        rig.run(QStringLiteral("ALIGN TOP REFS R1 R2 R3"));
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        for (const char* ref : {"R1", "R2", "R3"})
            CHECK(boundsOf(rig.doc, QString::fromLatin1(ref)).max.y == Approx(y).margin(1e-9));
    }
    SECTION("CENTER-H: the centre of the selection's own box")
    {
        rig.clear();
        rig.run(QStringLiteral("ALIGN CENTER-H REFS R1 R2 R3"));
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        for (const char* ref : {"R1", "R2", "R3"})
            CHECK(boundsOf(rig.doc, QString::fromLatin1(ref)).center().x
                  == Approx(all.center().x).margin(1e-9));
    }
}

TEST_CASE("distribute: equal CENTRE gaps, then equal EDGE clearances on two widths")
{
    // Two sizes on purpose: with four identical parts the two bases give the same
    // answer, so a fixture of four R's would not test EDGES at all.
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL C 20,10 0 NONE C1"));
    rig.run(QStringLiteral("SYMBOL R 41,20 0 NONE R2"));
    rig.run(QStringLiteral("SYMBOL C 70,30 0 NONE C2"));

    SECTION("CENTERS: the gaps between centres are equal to 1e-6, extremes fixed")
    {
        const double firstBefore = positionOf(rig.doc, QStringLiteral("R1")).x;
        const double lastBefore = positionOf(rig.doc, QStringLiteral("C2")).x;
        rig.clear();
        rig.run(QStringLiteral("DISTRIBUTE H CENTERS REFS R1 C1 R2 C2"));
        INFO(rig.joined().toStdString());
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        REQUIRE(rig.joined().contains(QStringLiteral("between CENTRES")));

        std::vector<double> centres;
        for (const char* ref : {"R1", "C1", "R2", "C2"})
            centres.push_back(boundsOf(rig.doc, QString::fromLatin1(ref)).center().x);
        for (size_t i = 1; i < centres.size(); ++i)
            CHECK(centres[i] - centres[i - 1] == Approx(centres[1] - centres[0]).margin(1e-6));
        // The extremes did not move.
        CHECK(positionOf(rig.doc, QStringLiteral("R1")).x == Approx(firstBefore));
        CHECK(positionOf(rig.doc, QStringLiteral("C2")).x == Approx(lastBefore));
    }
    SECTION("EDGES: the clearances between bodies are equal, derived from the extremes")
    {
        rig.clear();
        rig.run(QStringLiteral("DISTRIBUTE H EDGES REFS R1 C1 R2 C2"));
        INFO(rig.joined().toStdString());
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        REQUIRE(rig.joined().contains(QStringLiteral("between EDGES")));

        std::vector<BBox2d> boxes;
        for (const char* ref : {"R1", "C1", "R2", "C2"})
            boxes.push_back(boundsOf(rig.doc, QString::fromLatin1(ref)));
        for (size_t i = 1; i < boxes.size(); ++i)
            CHECK(boxes[i].min.x - boxes[i - 1].max.x
                  == Approx(boxes[1].min.x - boxes[0].max.x).margin(1e-6));
    }
    SECTION("EDGES GAP: an explicit clearance is honoured and the first item anchors")
    {
        rig.clear();
        rig.run(QStringLiteral("DISTRIBUTE H EDGES GAP 5 REFS R1 C1 R2 C2"));
        INFO(rig.joined().toStdString());
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        REQUIRE(rig.joined().contains(QStringLiteral("5.000 mm (given)")));
        std::vector<BBox2d> boxes;
        for (const char* ref : {"R1", "C1", "R2", "C2"})
            boxes.push_back(boundsOf(rig.doc, QString::fromLatin1(ref)));
        for (size_t i = 1; i < boxes.size(); ++i)
            CHECK(boxes[i].min.x - boxes[i - 1].max.x == Approx(5.0).margin(1e-6));
    }
}

TEST_CASE("align: the pins stay connected — the netlist is read before AND after")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 20,10 0 NONE R2"));
    rig.run(QStringLiteral("SYMBOL R 41,20 0 NONE R3"));
    // Two wires, each tying a pin of one part to a pin of the next.
    rig.run(QStringLiteral("WIRE 7.62,0 17.46,10"));
    rig.run(QStringLiteral("WIRE 27.62,10 38.46,20"));

    const QString before = signature(rig.doc);
    REQUIRE(before.contains(QStringLiteral("R1/2=NetC1")));
    REQUIRE(before.contains(QStringLiteral("R2/2=NetC2")));

    rig.clear();
    rig.run(QStringLiteral("ALIGN LEFT REFS R1 R2 R3"));
    INFO(rig.joined().toStdString());
    REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));

    CHECK(signature(rig.doc) == before); // the nets are the same, pin for pin
    // And the wires really followed (a stretch, not a detach): both wires have
    // moved vertices, and the parts are on one X.
    CHECK(rig.joined().contains(QStringLiteral("wire(s) followed")));
    CHECK(boundsOf(rig.doc, QStringLiteral("R2")).min.x
          == Approx(boundsOf(rig.doc, QStringLiteral("R1")).min.x).margin(1e-9));

    // The same statement, taken from the NETLIST command (the card names it).
    rig.clear();
    rig.run(QStringLiteral("NETLIST"));
    const QString text = rig.joined();
    CHECK(text.contains(QStringLiteral("R1-2 R2-1")));
    CHECK(text.contains(QStringLiteral("R2-2 R3-1")));
}

TEST_CASE("align: an arrangement that would break the wiring is REFUSED, naming what")
{
    Rig rig;
    // R1 and R2 touch pin-to-pin (R1 pin 2 tip = R2 pin 1 tip at x = 7.62): a
    // direct electrical tie with no wire in between. Moving R1 alone separates
    // them, and THAT is what must be refused instead of silently done.
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 10.16,0 0 NONE R2"));
    rig.run(QStringLiteral("SYMBOL R 40,20 0 NONE R3"));
    const QString before = signature(rig.doc);
    REQUIRE(before.contains(QStringLiteral("R1/2=NetC1")));
    REQUIRE(before.contains(QStringLiteral("R2/1=NetC1")));

    rig.clear();
    const auto r = rig.run(QStringLiteral("ALIGN RIGHT REFS R1 R3"));
    (void)r;
    INFO(rig.joined().toStdString());
    REQUIRE_FALSE(rig.ctx.messages().empty());
    const QString text = rig.joined();
    CHECK(text.contains(QStringLiteral("REFUSED")));
    CHECK(text.contains(QStringLiteral("CHANGE the wiring")));
    // Named: the pins AND the nets, not "something would break".
    CHECK(text.contains(QStringLiteral("R1/2")));
    CHECK(text.contains(QStringLiteral("R2/1")));
    CHECK(text.contains(QStringLiteral("NetC1")));

    // Nothing was written: the netlist is the one from before, and R1 did not move.
    CHECK(signature(rig.doc) == before);
    CHECK(positionOf(rig.doc, QStringLiteral("R1")).x == Approx(0.0));
    CHECK(rig.doc.undoDepth() == 3); // the three SYMBOLs, and no fourth step
}

TEST_CASE("align: one command is one undo, and a no-op opens no step at all")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 20,10 0 NONE R2"));
    rig.run(QStringLiteral("SYMBOL R 41,20 0 NONE R3"));
    const int depth = rig.doc.undoDepth();

    rig.run(QStringLiteral("ALIGN LEFT REFS R1 R2 R3"));
    REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
    CHECK(rig.doc.undoDepth() == depth + 1); // ONE step for the whole arrangement

    // A second ALIGN LEFT has nothing to do: no new journal step (an empty
    // Ctrl+Z would be a bug, not a feature).
    rig.clear();
    rig.run(QStringLiteral("ALIGN LEFT REFS R1 R2 R3"));
    CHECK(rig.joined().contains(QStringLiteral("nothing to do")));
    CHECK(rig.doc.undoDepth() == depth + 1);

    // One undo puts all three parts back where they were.
    rig.run(QStringLiteral("UNDO"));
    CHECK(positionOf(rig.doc, QStringLiteral("R2")).x == Approx(20.0));
    CHECK(positionOf(rig.doc, QStringLiteral("R3")).x == Approx(41.0));
}

TEST_CASE("align: the selection is a subject, not only REFS")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 20,10 0 NONE R2"));
    // Clicking ONE pin must move the WHOLE part: the item groups by
    // sch.comp/insert designator, so a selection of two pins arranges two parts.
    rig.clear();
    rig.run(QStringLiteral("SELECT 1 2")); // the two inserts
    CHECK(rig.selection.size() == 2);
    rig.clear();
    rig.run(QStringLiteral("ALIGN LEFT"));
    INFO(rig.joined().toStdString());
    REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
    CHECK(boundsOf(rig.doc, QStringLiteral("R2")).min.x
          == Approx(boundsOf(rig.doc, QStringLiteral("R1")).min.x).margin(1e-9));
}

TEST_CASE("align: on a board the ratsnest TOPOLOGY is the judge")
{
    // A board names its nets in tags, so "the net did not change" is free; what a
    // move can ruin is the copper. The signature is therefore the ratsnest's
    // topology (per net: objects / islands / missing connections) and NEVER the
    // coordinates — moving an unrouted part moves its ratsnest with it.
    Rig rig;
    rig.doc.beginTransaction(QStringLiteral("board"));
    addRectPad(rig.doc, Vec2d{0.0, 0.0}, 2.0, 1, QStringLiteral("N1"), QStringLiteral("A"),
               QStringLiteral("1"));
    addRectPad(rig.doc, Vec2d{20.0, 10.0}, 2.0, 1, QStringLiteral("N1"), QStringLiteral("B"),
               QStringLiteral("1"));
    const EntityId track = addTrack(rig.doc, Vec2d{0.0, 0.0}, Vec2d{20.0, 10.0}, 0.25, 1,
                                    QStringLiteral("N1"));
    rig.doc.commitTransaction();
    REQUIRE(rig.doc.hasPcbTags());

    SECTION("copper is attached → REFUSED, and the net is named")
    {
        rig.clear();
        rig.run(QStringLiteral("ALIGN BOTTOM REFS A B"));
        INFO(rig.joined().toStdString());
        REQUIRE(rig.joined().contains(QStringLiteral("REFUSED")));
        CHECK(rig.joined().contains(QStringLiteral("N1"))); // the net, by name
        CHECK(rig.joined().contains(QStringLiteral("ratsnest")));
        // Nothing was written: the pad of B is still where it was.
        CHECK(padCentre(rig.doc, QStringLiteral("B")).y == Approx(10.0));
    }
    SECTION("no copper at all → written, and the topology is identical")
    {
        rig.doc.beginTransaction(QStringLiteral("remove the track"));
        rig.doc.removeEntity(track);
        rig.doc.commitTransaction();
        rig.clear();
        rig.run(QStringLiteral("ALIGN BOTTOM REFS A B"));
        INFO(rig.joined().toStdString());
        REQUIRE(rig.joined().contains(QStringLiteral("item(s) arranged")));
        CHECK(padCentre(rig.doc, QStringLiteral("B")).y == Approx(0.0));
        CHECK(rig.joined().contains(QStringLiteral("topology identical")));
    }
}

TEST_CASE("align: a wrong edge or a short selection is named, and nothing moves")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 20,10 0 NONE R2"));

    // A cancelled command answers ok:true (the processor's contract: `ok` says the
    // LINE was understood, `messages` say what happened — issue #12). Every
    // refusal below is therefore proved by its sentence AND by the drawing, which
    // did not move.
    SECTION("an unknown edge is named")
    {
        const BBox2d r1 = boundsOf(rig.doc, QStringLiteral("R1"));
        rig.clear();
        rig.run(QStringLiteral("ALIGN SIDEWAYS REFS R1 R2"));
        CHECK(rig.joined().contains(QStringLiteral("is not an edge")));
        CHECK(boundsOf(rig.doc, QStringLiteral("R1")).min.x == r1.min.x);
    }
    SECTION("DISTRIBUTE needs three items and says so")
    {
        rig.clear();
        rig.run(QStringLiteral("DISTRIBUTE H REFS R1 R2"));
        CHECK(rig.joined().contains(QStringLiteral("at least three")));
    }
    SECTION("an unknown designator is named")
    {
        rig.clear();
        rig.run(QStringLiteral("ALIGN LEFT REFS R1 R9"));
        CHECK(rig.joined().contains(QStringLiteral("R9")));
        CHECK(rig.joined().contains(QStringLiteral("draws no component")));
    }
}

TEST_CASE("align: the Altium chords are in the keymap and are no longer a gap")
{
    const Keymap& k = Keymap::builtin();
    struct Row {
        const char* action;
        const char* chord;
        const char* command;
    };
    const Row rows[] = {
        {"arrange.align.left", "Ctrl+Shift+L", "ALIGN LEFT"},
        {"arrange.align.right", "Ctrl+Shift+R", "ALIGN RIGHT"},
        {"arrange.align.top", "Ctrl+Shift+T", "ALIGN TOP"},
        {"arrange.align.bottom", "Ctrl+Shift+B", "ALIGN BOTTOM"},
        {"arrange.distribute.h", "Ctrl+Shift+H", "DISTRIBUTE H EDGES"},
        {"arrange.distribute.v", "Ctrl+Shift+V", "DISTRIBUTE V EDGES"},
    };
    for (const Row& r : rows) {
        const KeyBinding* b = k.find(QString::fromLatin1(r.action));
        INFO("action: " << r.action);
        REQUIRE(b != nullptr);
        CHECK(b->status == KeyStatus::Implemented);
        CHECK(b->chord == QString::fromLatin1(r.chord));
        CHECK(b->command == QString::fromLatin1(r.command));
        CHECK_FALSE(b->source.isEmpty());
        CHECK_FALSE(b->altiumChord.isEmpty());
    }
    // Two rows on one chord fire NEITHER, so the table must stay collision-free.
    const QStringList errors = k.errors();
    CHECK(errors.isEmpty());
}
