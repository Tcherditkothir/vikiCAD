#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <vector>

#include <QString>
#include <QStringList>

#include "cmd/CommandProcessor.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/EntitiesEx.h"
#include "doc/SelectionSet.h"
#include "sch/Drag.h"
#include "sch/Geometry.h"
#include "sch/Netlist.h"

// GUI schéma: glisser un composant (ou un fil, un label) à la souris — the CORE
// proof. The gesture is one rule (sch/Drag.h): a PURE plan, an apply in an OPEN
// transaction, and a named refusal when a pin would fall on another net.
//
// Acceptance criteria of the card, one test each:
//   * a symbol dragged by 5.08 mm moves ALL its entities, the connected wires
//     FOLLOW (rubber-band), and ONE undo takes everything back;
//   * a destination that creates a net conflict is REFUSED BY NAME, nothing is
//     written, and the plan is still PURE (the document never mutated);
//   * a label and a wire are tested SEPARATELY;
//   * the wiring verdict is a structural signature (auto NetC<n> names never
//     make a pure translation look like a wiring change);
//   * applySheetDrag REFUSES outside a transaction.
//
// The parts are real: they come from the shipped symbol library through SYMBOL,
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

// The entity id of the (single) wire, or of a labelled text by its role.
EntityId wireOf(const Document& doc)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("sch.role")).toString()
                        == QLatin1String("wire"))
            return id;
    }
    return kInvalidEntityId;
}
EntityId textOf(const Document& doc, const QString& role)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("sch.role")).toString() == role)
            return id;
    }
    return kInvalidEntityId;
}

std::vector<Vec2d> wireVertices(const Document& doc, EntityId id)
{
    std::vector<Vec2d> out;
    const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(id));
    if (p)
        for (const PolyVertex& v : p->vertices())
            out.push_back(v.pos);
    return out;
}

BBox2d symbolBox(const Document& doc, const QString& ref)
{
    const Entity* e = doc.entity(insertOf(doc, ref));
    return e ? doc.entityBounds(*e) : BBox2d{};
}

// `ref.pin → net`, sorted: the electrical truth a drag must not change.
QString signature(const Document& doc)
{
    QStringList lines;
    const sch::Netlist nl = sch::buildNetlist(doc);
    for (const sch::NetEntry& n : nl.nets)
        for (const sch::NetPin& p : n.pins)
            lines << QStringLiteral("%1/%2=%3").arg(p.designator, p.pin, n.name);
    lines.sort();
    return lines.join(QLatin1Char(' '));
}

} // namespace

TEST_CASE("sch drag: a symbol moved by 5.08 mm carries its wires — one undo")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 20,10 0 NONE R2"));
    // A wire tying R1 pin 2 (tip 7.62,0) to R2 pin 1 (tip 12.54,10-ish): use
    // the same coordinates the ALIGN proof measured on the shipped symbol.
    rig.run(QStringLiteral("WIRE 7.62,0 17.46,10"));
    const EntityId wire = wireOf(rig.doc);
    REQUIRE(wire != kInvalidEntityId);
    const auto beforeVerts = wireVertices(rig.doc, wire);
    const BBox2d boxBefore = symbolBox(rig.doc, QStringLiteral("R1"));
    const QString netsBefore = signature(rig.doc);
    const int depth = rig.doc.undoDepth();

    // The press at the symbol's body (0,0) grabs the whole part.
    const sch::SheetDragTarget t =
        sch::sheetDragTargetAt(rig.doc, Vec2d{0.0, 0.0}, 0.6);
    REQUIRE(t.kind == sch::SheetDragKind::Symbol);
    CHECK(t.ref == QStringLiteral("R1"));

    // PURE: planSheetDrag must not mutate the document at all.
    const sch::SheetDragPlan plan =
        sch::planSheetDrag(rig.doc, t, Vec2d{0.0, 0.0}, Vec2d{5.08, 0.0});
    INFO(plan.error.toStdString());
    REQUIRE(plan.ok);
    CHECK(plan.wiringChecked);
    CHECK_FALSE(plan.wiringRefused);
    CHECK(signature(rig.doc) == netsBefore);            // plan is pure
    CHECK(positionOf(rig.doc, QStringLiteral("R1")).x == Approx(0.0)); // not moved yet

    // The wire FOLLOWS: at least one vertex moved by the same delta.
    const auto it = std::find_if(plan.items.begin(), plan.items.end(),
                                 [&](const sch::SheetDragItem& i) { return i.id == wire; });
    REQUIRE(it != plan.items.end());
    REQUIRE_FALSE(it->polyline.empty());
    CHECK(plan.followed >= 1);

    // Apply in ONE transaction opened by the caller = ONE undo.
    sch::SheetDragPlan written;
    {
        TransactionScope tx(rig.doc, QStringLiteral("SCHDRAG"));
        REQUIRE(sch::applySheetDrag(rig.doc, plan, &written));
        tx.commit();
    }
    REQUIRE(written.ok);
    CHECK(positionOf(rig.doc, QStringLiteral("R1")).x == Approx(5.08).margin(1e-9));
    CHECK(symbolBox(rig.doc, QStringLiteral("R1")).min.x
          == Approx(boxBefore.min.x + 5.08).margin(1e-9));
    const auto afterVerts = wireVertices(rig.doc, wire);
    REQUIRE(afterVerts.size() == beforeVerts.size());
    // The vertex that sat on the moved pin's tip (7.62,0) followed the part.
    bool stretched = false;
    for (size_t i = 0; i < afterVerts.size(); ++i)
        if (std::abs(afterVerts[i].x - (beforeVerts[i].x + 5.08)) < 1e-6)
            stretched = true;
    CHECK(stretched);
    CHECK(signature(rig.doc) == netsBefore);          // wiring unchanged
    CHECK(rig.doc.undoDepth() == depth + 1);           // ONE step

    rig.run(QStringLiteral("UNDO"));
    CHECK(positionOf(rig.doc, QStringLiteral("R1")).x == Approx(0.0).margin(1e-9));
    bool restored = true;
    const auto back = wireVertices(rig.doc, wire);
    if (back.size() != beforeVerts.size())
        restored = false;
    else
        for (size_t i = 0; i < back.size(); ++i)
            if (std::abs(back[i].x - beforeVerts[i].x) > 1e-9
                || std::abs(back[i].y - beforeVerts[i].y) > 1e-9)
                restored = false;
    CHECK(restored); // the wire came back too
    CHECK(signature(rig.doc) == netsBefore);
}

TEST_CASE("sch drag: a destination that merges two nets is REFUSED BY NAME")
{
    Rig rig;
    // R1 and R2 touch pin-to-pin (R1/2 tip = R2/1 tip at x = 7.62): a direct
    // electrical tie. Dragging R1 away would break it; dragging it ONTO a third
    // part's node would merge two nets. Both are refused by the same verdict.
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("SYMBOL R 10.16,0 0 NONE R2"));
    const QString before = signature(rig.doc);
    REQUIRE(before.contains(QStringLiteral("R1/2")));
    REQUIRE(before.contains(QStringLiteral("R2/1")));
    const int depth = rig.doc.undoDepth();

    const sch::SheetDragTarget t =
        sch::sheetDragTargetAt(rig.doc, Vec2d{0.0, 0.0}, 0.6);
    REQUIRE(t.kind == sch::SheetDragKind::Symbol);
    // Move R1 far away: the pin-to-pin tie to R2 would be lost.
    const sch::SheetDragPlan plan =
        sch::planSheetDrag(rig.doc, t, Vec2d{0.0, 0.0}, Vec2d{50.0, 0.0});
    INFO(plan.error.toStdString());
    CHECK_FALSE(plan.ok);
    CHECK(plan.wiringRefused);
    CHECK(plan.error.contains(QStringLiteral("refused")));
    CHECK(plan.error.contains(QStringLiteral("CHANGE the wiring")));
    // Named: the pins whose group would change, in the changedPins list.
    REQUIRE_FALSE(plan.changedPins.isEmpty());
    const QString named = plan.changedPins.join(QLatin1Char('\n'));
    CHECK(named.contains(QStringLiteral("R1/2")));
    CHECK(named.contains(QStringLiteral("R2/1")));
    // Nothing was written: the plan carries no items, the document is intact.
    CHECK(plan.items.empty());
    CHECK(plan.entities == 0);
    CHECK(signature(rig.doc) == before);
    CHECK(positionOf(rig.doc, QStringLiteral("R1")).x == Approx(0.0));
    CHECK(rig.doc.undoDepth() == depth);

    // applySheetDrag refuses a refused plan too (defence in depth).
    sch::SheetDragPlan written;
    TransactionScope tx(rig.doc, QStringLiteral("SCHDRAG"));
    CHECK_FALSE(sch::applySheetDrag(rig.doc, plan, &written));
    tx.rollback();
    CHECK(signature(rig.doc) == before);
}

TEST_CASE("sch drag: a net label moves alone, and its connx tag follows")
{
    Rig rig;
    // A label anchored in EMPTY space: the card wants the LABEL tested
    // SEPARATELY, and a label sitting on a wire would lose the press to the wire
    // (the card's own priority: wire > label). Here the label is the only target.
    rig.run(QStringLiteral("NLABEL SIG 30,30"));
    const EntityId label = textOf(rig.doc, QStringLiteral("netlabel"));
    REQUIRE(label != kInvalidEntityId);
    const double connBefore =
        rig.doc.entity(label)->extra().value(QStringLiteral("sch.connx")).toDouble();
    const int depth = rig.doc.undoDepth();

    // Press on the label's electrical anchor (its connection point).
    const sch::SheetDragTarget t =
        sch::sheetDragTargetAt(rig.doc, Vec2d{30.0, 30.0}, 0.6);
    REQUIRE(t.kind == sch::SheetDragKind::Label);
    CHECK(t.object == QStringLiteral("SIG"));

    const sch::SheetDragPlan plan =
        sch::planSheetDrag(rig.doc, t, Vec2d{30.0, 30.0}, Vec2d{30.0, 35.08});
    INFO(plan.error.toStdString());
    REQUIRE(plan.ok);
    // A label carries ONE entity (itself): no rubber-band on a name.
    CHECK(plan.followed == 0);
    CHECK(plan.entities == 1);

    TransactionScope tx(rig.doc, QStringLiteral("SCHDRAG"));
    REQUIRE(sch::applySheetDrag(rig.doc, plan));
    tx.commit();
    const Entity* after = rig.doc.entity(label);
    REQUIRE(after);
    // The electrical anchor moved with the text: the netlist still reads the
    // node at the label's NEW place, not the old one.
    CHECK(after->extra().value(QStringLiteral("sch.connx")).toDouble()
          == Approx(connBefore).margin(1e-9));   // x unchanged by this delta
    CHECK(after->extra().value(QStringLiteral("sch.conny")).toDouble()
          == Approx(35.08).margin(1e-9));        // y followed
    CHECK(rig.doc.undoDepth() == depth + 1);
    rig.run(QStringLiteral("UNDO"));
    CHECK(rig.doc.entity(label)->extra().value(QStringLiteral("sch.conny")).toDouble()
          == Approx(30.0).margin(1e-9));
}

TEST_CASE("sch drag: a wire segment moves both ends; a wire END moves one")
{
    Rig rig;
    rig.run(QStringLiteral("WIRE 0,0 10,0 20,10"));
    const EntityId wire = wireOf(rig.doc);
    REQUIRE(wire != kInvalidEntityId);
    const auto before = wireVertices(rig.doc, wire);
    REQUIRE(before.size() == 3);

    SECTION("segment: a press on the BODY translates the whole wire")
    {
        const sch::SheetDragTarget t =
            sch::sheetDragTargetAt(rig.doc, Vec2d{5.0, 0.0}, 0.6);
        REQUIRE(t.kind == sch::SheetDragKind::Wire);
        const sch::SheetDragPlan plan =
            sch::planSheetDrag(rig.doc, t, Vec2d{5.0, 0.0}, Vec2d{5.0, 2.54});
        INFO(plan.error.toStdString());
        REQUIRE(plan.ok);
        REQUIRE(plan.entities == 1);
        REQUIRE(plan.items.front().polyline.empty()); // translate, not stretch
        TransactionScope tx(rig.doc, QStringLiteral("SCHDRAG"));
        REQUIRE(sch::applySheetDrag(rig.doc, plan));
        tx.commit();
        const auto after = wireVertices(rig.doc, wire);
        for (size_t i = 0; i < after.size(); ++i) {
            CHECK(after[i].x == Approx(before[i].x).margin(1e-9));
            CHECK(after[i].y == Approx(before[i].y + 2.54).margin(1e-9));
        }
    }
    SECTION("end: a press near a VERTEX stretches that end only")
    {
        const sch::SheetDragTarget t =
            sch::sheetDragTargetAt(rig.doc, Vec2d{0.0, 0.0}, 0.6);
        REQUIRE(t.kind == sch::SheetDragKind::WireEnd);
        CHECK(t.atStart);
        const sch::SheetDragPlan plan =
            sch::planSheetDrag(rig.doc, t, Vec2d{0.0, 0.0}, Vec2d{0.0, 5.08});
        INFO(plan.error.toStdString());
        REQUIRE(plan.ok);
        // The grabbed wire itself is a stretched polyline (one vertex moves).
        const auto it = std::find_if(plan.items.begin(), plan.items.end(),
                                     [&](const sch::SheetDragItem& i) { return i.id == wire; });
        REQUIRE(it != plan.items.end());
        REQUIRE_FALSE(it->polyline.empty());
        CHECK(it->polyline.front().y == Approx(5.08).margin(1e-9));
        CHECK(it->polyline.back().x == Approx(before.back().x).margin(1e-9));
        CHECK(it->polyline.back().y == Approx(before.back().y).margin(1e-9));
    }
}

TEST_CASE("sch drag: applySheetDrag refuses outside a transaction")
{
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    const sch::SheetDragTarget t =
        sch::sheetDragTargetAt(rig.doc, Vec2d{0.0, 0.0}, 0.6);
    const sch::SheetDragPlan plan =
        sch::planSheetDrag(rig.doc, t, Vec2d{0.0, 0.0}, Vec2d{2.54, 0.0});
    REQUIRE(plan.ok);
    const int depth = rig.doc.undoDepth();
    sch::SheetDragPlan written;
    CHECK_FALSE(sch::applySheetDrag(rig.doc, plan, &written));
    CHECK(written.error.contains(QStringLiteral("no transaction")));
    CHECK(positionOf(rig.doc, QStringLiteral("R1")).x == Approx(0.0));
    CHECK(rig.doc.undoDepth() == depth);
}

TEST_CASE("sch drag: a pure translation keeps the structural signature")
{
    // The trap the card names: auto net names (NetC1, NetC2…) are assigned by
    // DRAW ORDER, so a translation that keeps every connection MUST NOT be
    // refused just because a name shifted. This test moves a whole isolated part
    // with a stub wire: the group is unchanged, the plan is written.
    Rig rig;
    rig.run(QStringLiteral("SYMBOL R 0,0 0 NONE R1"));
    rig.run(QStringLiteral("WIRE 7.62,0 15,0"));
    const QString before = sch::structuralSignature(sch::buildNetlist(rig.doc));
    REQUIRE_FALSE(before.isEmpty());

    const sch::SheetDragTarget t =
        sch::sheetDragTargetAt(rig.doc, Vec2d{0.0, 0.0}, 0.6);
    const sch::SheetDragPlan plan =
        sch::planSheetDrag(rig.doc, t, Vec2d{0.0, 0.0}, Vec2d{5.08, 0.0});
    INFO(plan.error.toStdString());
    REQUIRE(plan.ok);
    CHECK(plan.signatureBefore == plan.signatureAfter);
    CHECK(plan.signature.contains(QStringLiteral("identical")));
    // performSheetDrag (the whole gesture in ONE transaction) works too.
    const sch::SheetDragPlan done =
        sch::performSheetDrag(rig.doc, t, Vec2d{0.0, 0.0}, Vec2d{5.08, 0.0});
    INFO(done.error.toStdString());
    REQUIRE(done.ok);
    CHECK(sch::structuralSignature(sch::buildNetlist(rig.doc)) == before);
}

TEST_CASE("sch drag: a junction and an empty press are handled by name")
{
    Rig rig;
    // A junction is the LOWEST-priority target (the card's order ends with it),
    // so a junction drawn ON a wire loses the press to that wire — which is the
    // intended rule. To test the junction itself, place it in empty space where
    // it is the only thing under the pointer.
    rig.run(QStringLiteral("JUNCTION 5,5"));
    const EntityId dot = textOf(rig.doc, QStringLiteral("junction"));
    REQUIRE(dot != kInvalidEntityId);
    const sch::SheetDragTarget t =
        sch::sheetDragTargetAt(rig.doc, Vec2d{5.0, 5.0}, 0.6);
    REQUIRE(t.kind == sch::SheetDragKind::Junction);
    const sch::SheetDragPlan plan =
        sch::planSheetDrag(rig.doc, t, Vec2d{5.0, 5.0}, Vec2d{5.0, 10.08});
    INFO(plan.error.toStdString());
    REQUIRE(plan.ok);
    CHECK(plan.entities == 1);

    // A press in empty space grabs nothing, and the plan says so.
    const sch::SheetDragTarget none =
        sch::sheetDragTargetAt(rig.doc, Vec2d{100.0, 100.0}, 0.6);
    CHECK(none.kind == sch::SheetDragKind::None);
    const sch::SheetDragPlan empty =
        sch::planSheetDrag(rig.doc, none, Vec2d{100.0, 100.0}, Vec2d{110.0, 100.0});
    CHECK_FALSE(empty.ok);
    CHECK_FALSE(empty.error.isEmpty());
}
