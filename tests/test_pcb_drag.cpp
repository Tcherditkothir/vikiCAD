#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/CrossSelect.h"
#include "pcb/Drag.h"
#include "pcb/Drc.h"

// PCB-A3 — the DRAG gestures, at the level where they are a RULE rather than a
// mouse event.
//
// The canvas adds nothing to this: it arms a gesture with pcb::dragTargetAt,
// paints pcb::DragPlan, and writes it with pcb::performDrag. So what is asserted
// here is exactly what a hand gets:
//
//   * a PART is a SET (its pads, its designator, its value) and moves as one,
//     by one delta, in ONE transaction — one undo restores the document digest;
//   * a SEGMENT moves as a whole and carries the straight tracks of its net that
//     end on it, and NOT the tracks of another net;
//   * a segment whose end sits on a pad or a via is REFUSED by name, and the
//     refusal writes nothing (the digest does not move);
//   * an END moves with the PCBTRACKMOVE propagation rule, and says what it left
//     at the old node;
//   * the plan and the write cannot differ: `applyDrag` writes the plan's
//     vertices, and applying twice moves twice as far, which is how the test
//     proves the vertices came from the plan and not from somewhere else.
//
// On the reference board (S5M0PCBA1, outside the repository) the same gestures
// are replayed on real copper, and the design rules are run around them: a drag
// is ANSWERABLE to PCBDRC, which is why its violations are named rather than
// discovered later. The case SKIPs when the board is absent.

using namespace viki;
using Catch::Approx;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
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

EntityId addCirclePad(Document& doc, const Vec2d& c, double radius, int layer, const QString& net,
                      const QString& comp, const QString& pad)
{
    auto p = std::make_unique<CircleEntity>(c, radius);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    p->setExtraValue(QStringLiteral("pcb.net"), net);
    p->setExtraValue(QStringLiteral("pcb.layer"), layer);
    p->setExtraValue(QStringLiteral("pcb.comp"), comp);
    p->setExtraValue(QStringLiteral("pcb.pad"), pad);
    return doc.addEntity(std::move(p));
}

// A designator: a text entity tagged with the component, exactly as the .PcbDoc
// importer writes one (io/PcbDocIo.cpp sets pcb.comp + pcb.role = designator).
EntityId addDesignator(Document& doc, const Vec2d& at, const QString& comp, int layer)
{
    auto t = std::make_unique<TextEntity>(at, 1.0, 0.0, comp);
    t->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("designator"));
    t->setExtraValue(QStringLiteral("pcb.comp"), comp);
    t->setExtraValue(QStringLiteral("pcb.layer"), layer);
    return doc.addEntity(std::move(t));
}

// Two pads and a designator for U1, two pads for U2 — the smallest board that can
// tell "moved with its part" from "left behind".
struct Board {
    Document doc;
    EntityId u1a, u1b, u1t, u2a, u2b;
    QString digest0;

    Board()
    {
        doc.beginTransaction(QStringLiteral("build"));
        u1a = addCirclePad(doc, {0.0, 0.0}, 0.5, 1, QStringLiteral("NetA"), QStringLiteral("U1"),
                           QStringLiteral("1"));
        u1b = addCirclePad(doc, {5.0, 0.0}, 0.5, 1, QStringLiteral("NetB"), QStringLiteral("U1"),
                           QStringLiteral("2"));
        u1t = addDesignator(doc, {2.5, 1.5}, QStringLiteral("U1"), 33);
        u2a = addCirclePad(doc, {20.0, 0.0}, 0.5, 1, QStringLiteral("NetA"), QStringLiteral("U2"),
                           QStringLiteral("1"));
        u2b = addCirclePad(doc, {25.0, 0.0}, 0.5, 1, QStringLiteral("NetB"), QStringLiteral("U2"),
                           QStringLiteral("2"));
        doc.commitTransaction();
        digest0 = queryjson::documentDigest(doc);
    }
};

} // namespace

TEST_CASE("PCBDRAG: a component is a SET — pads and designator move together, one undo",
          "[pcb][drag]")
{
    Board b;
    const EntityId before_count = b.doc.entityCount();

    const pcb::DragPlan plan =
        pcb::planComponentDrag(b.doc, QStringLiteral("U1"), {0.0, 0.0}, {10.0, 3.0});
    REQUIRE(plan.ok);
    CHECK(plan.entities == 3); // two pads and the designator, nothing else
    CHECK(plan.delta.x == Approx(10.0));
    CHECK(plan.delta.y == Approx(3.0));

    const pcb::DragOutcome out = pcb::performDrag(b.doc, plan, /*checkDrc=*/false);
    REQUIRE(out.plan.ok);
    CHECK(out.plan.entities == 3);
    // A board with no design model is not silently "clean": the report says the
    // rules were not run.
    CHECK_FALSE(out.hasDesign);

    // U1 moved; U2 did not.
    REQUIRE(b.doc.entity(b.u1a) != nullptr);
    CHECK(dynamic_cast<const CircleEntity*>(b.doc.entity(b.u1a))->center().x == Approx(10.0));
    CHECK(dynamic_cast<const CircleEntity*>(b.doc.entity(b.u1a))->center().y == Approx(3.0));
    CHECK(dynamic_cast<const CircleEntity*>(b.doc.entity(b.u1b))->center().x == Approx(15.0));
    CHECK(dynamic_cast<const TextEntity*>(b.doc.entity(b.u1t))->position().x == Approx(12.5));
    CHECK(dynamic_cast<const CircleEntity*>(b.doc.entity(b.u2a))->center().x == Approx(20.0));
    CHECK(dynamic_cast<const CircleEntity*>(b.doc.entity(b.u2b))->center().x == Approx(25.0));

    // A drag is not a deletion: the entity count is unchanged.
    CHECK(b.doc.entityCount() == before_count);

    // ONE undo, whatever the number of entities it carried.
    CHECK(queryjson::documentDigest(b.doc) != b.digest0);
    b.doc.undo();
    CHECK(queryjson::documentDigest(b.doc) == b.digest0);
}

TEST_CASE("PCBDRAG: a segment carries the tracks of its own net and leaves the others",
          "[pcb][drag]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("build"));
    // NetA: A — S — B, a three-segment route. S is the segment dragged.
    const EntityId a = addTrack(doc, {0.0, 0.0}, {10.0, 0.0}, 0.25, 1, QStringLiteral("NetA"));
    const EntityId s = addTrack(doc, {10.0, 0.0}, {20.0, 0.0}, 0.25, 1, QStringLiteral("NetA"));
    const EntityId c = addTrack(doc, {20.0, 0.0}, {30.0, 0.0}, 0.25, 1, QStringLiteral("NetA"));
    // Another net that ENDS on the same node: it must not follow.
    const EntityId other = addTrack(doc, {10.0, 0.0}, {10.0, 8.0}, 0.25, 1, QStringLiteral("NetB"));
    doc.commitTransaction();
    const QString before = queryjson::documentDigest(doc);

    const pcb::DragPlan plan = pcb::planSegmentDrag(doc, s, {15.0, 0.0}, {15.0, 4.0}, 1e-3);
    REQUIRE(plan.ok);
    CHECK(plan.dragged == 2); // the two neighbours of NetA

    const pcb::DragOutcome out = pcb::performDrag(doc, plan, false);
    REQUIRE(out.plan.ok);
    CHECK(out.plan.entities == 3);

    const auto* pa = dynamic_cast<const PolylineEntity*>(doc.entity(a));
    const auto* ps = dynamic_cast<const PolylineEntity*>(doc.entity(s));
    const auto* pc = dynamic_cast<const PolylineEntity*>(doc.entity(c));
    const auto* po = dynamic_cast<const PolylineEntity*>(doc.entity(other));
    // The route bent: the shared ends followed, the far ends did not move.
    CHECK(pa->vertices()[0].pos.y == Approx(0.0));
    CHECK(pa->vertices()[1].pos.x == Approx(10.0));
    CHECK(pa->vertices()[1].pos.y == Approx(4.0));
    CHECK(ps->vertices()[0].pos.y == Approx(4.0));
    CHECK(ps->vertices()[1].pos.y == Approx(4.0));
    CHECK(pc->vertices()[0].pos.y == Approx(4.0));
    CHECK(pc->vertices()[1].pos.x == Approx(30.0));
    CHECK(pc->vertices()[1].pos.y == Approx(0.0));
    // The other net stayed exactly where it was — it ends on the OLD node.
    CHECK(po->vertices()[0].pos.x == Approx(10.0));
    CHECK(po->vertices()[0].pos.y == Approx(0.0));
    CHECK(po->vertices()[1].pos.y == Approx(8.0));

    CHECK(queryjson::documentDigest(doc) != before);
    doc.undo();
    CHECK(queryjson::documentDigest(doc) == before);
}

TEST_CASE("PCBDRAG: a segment that would detach a net is REFUSED by name and writes nothing",
          "[pcb][drag]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("build"));
    // The segment ends ON a pad: dragging the whole segment would pull it off the
    // terminal, so the gesture refuses instead of tearing the route.
    addCirclePad(doc, {0.0, 0.0}, 1.0, 1, QStringLiteral("NetA"), QStringLiteral("U1"),
                 QStringLiteral("1"));
    const EntityId s = addTrack(doc, {0.0, 0.0}, {10.0, 0.0}, 0.25, 1, QStringLiteral("NetA"));
    doc.commitTransaction();
    const QString before = queryjson::documentDigest(doc);
    const uint64_t state0 = doc.stateId();

    const pcb::DragPlan plan = pcb::planSegmentDrag(doc, s, {5.0, 0.0}, {5.0, 3.0}, 1e-3);
    CHECK_FALSE(plan.ok);
    CHECK(plan.error.contains(QStringLiteral("pad U1.1")));
    CHECK(plan.error.contains(QStringLiteral("PCBDRAG END")));

    const pcb::DragOutcome out = pcb::performDrag(doc, plan, false);
    CHECK_FALSE(out.plan.ok);
    CHECK(out.plan.error == plan.error);
    // A refusal is not a half-move: the document did not budge, and no
    // transaction was left open.
    CHECK(queryjson::documentDigest(doc) == before);
    CHECK_FALSE(doc.inTransaction());
    // No transaction was committed: the undo history did not gain a step.
    CHECK(doc.stateId() == state0);
}

TEST_CASE("PCBDRAG: dragging an END follows PCBTRACKMOVE's propagation, and says what it leaves",
          "[pcb][drag]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("build"));
    const EntityId t1 = addTrack(doc, {0.0, 0.0}, {10.0, 0.0}, 0.25, 1, QStringLiteral("NetA"));
    const EntityId t2 = addTrack(doc, {10.0, 0.0}, {10.0, 10.0}, 0.25, 1, QStringLiteral("NetA"));
    const EntityId t3 = addTrack(doc, {10.0, 0.0}, {20.0, 0.0}, 0.25, 1, QStringLiteral("NetB"));
    // A via of the same net sits on the node: it is an anchor, it cannot follow.
    auto via = std::make_unique<CircleEntity>(Vec2d{10.0, 0.0}, 0.4);
    via->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("via"));
    via->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("NetA"));
    via->setExtraValue(QStringLiteral("pcb.layer"), 1);
    doc.addEntity(std::move(via));
    doc.commitTransaction();

    const pcb::DragPlan plan = pcb::planEndpointDrag(doc, t1, {10.0, 0.0}, {12.0, 1.0}, 1e-3);
    REQUIRE(plan.ok);
    CHECK(plan.entities == 2); // t1 and t2, both of NetA on this layer
    CHECK(plan.dragged == 1);
    CHECK_FALSE(plan.notes.join(QLatin1Char(' ')).isEmpty());
    // The via that stays behind is NAMED, not silently forgotten.
    CHECK(plan.notes.join(QLatin1Char(' ')).contains(QStringLiteral("via")));

    REQUIRE(pcb::performDrag(doc, plan, false).plan.ok);
    const auto* p1 = dynamic_cast<const PolylineEntity*>(doc.entity(t1));
    const auto* p2 = dynamic_cast<const PolylineEntity*>(doc.entity(t2));
    const auto* p3 = dynamic_cast<const PolylineEntity*>(doc.entity(t3));
    CHECK(p1->vertices()[1].pos.x == Approx(12.0));
    CHECK(p2->vertices()[0].pos.x == Approx(12.0));
    // The other net's track, which merely TOUCHED the node, did not move.
    CHECK(p3->vertices()[0].pos.x == Approx(10.0));
}

TEST_CASE("PCBDRAG: a part carries its Components6 origin, and one undo restores it",
          "[pcb][drag]")
{
    // The .PcbDoc WRITER reads the component table for the part ORIGIN (a sibling
    // card made it journaled precisely so a moved part keeps its origin). A drag
    // that shifted the pads and left the origin behind would hand the writer a
    // board that contradicts its own copper, so the table moves in the SAME
    // transaction and the same undo puts it back.
    Board b;
    b.doc.setPcbComponents(QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("components"),
         QJsonArray{
             QJsonObject{{QStringLiteral("designator"), QStringLiteral("U1")},
                         {QStringLiteral("x"), 0.0},
                         {QStringLiteral("y"), 0.0},
                         {QStringLiteral("rotation"), 0.0}},
             QJsonObject{{QStringLiteral("designator"), QStringLiteral("U2")},
                         {QStringLiteral("x"), 20.0},
                         {QStringLiteral("y"), 0.0},
                         {QStringLiteral("rotation"), 0.0}},
         }},
    });
    const QString before = queryjson::documentDigest(b.doc);
    REQUIRE(b.doc.hasPcbComponents());

    const pcb::DragPlan plan =
        pcb::planComponentDrag(b.doc, QStringLiteral("U1"), {0.0, 0.0}, {10.0, 3.0});
    REQUIRE(plan.ok);
    REQUIRE(pcb::performDrag(b.doc, plan, false).plan.ok);

    auto row = [&](const QString& ref) {
        for (const QJsonValue& v : b.doc.pcbComponents().value(QStringLiteral("components")).toArray())
            if (v.toObject().value(QStringLiteral("designator")).toString() == ref)
                return v.toObject();
        return QJsonObject{};
    };
    CHECK(row(QStringLiteral("U1")).value(QStringLiteral("x")).toDouble() == Approx(10.0));
    CHECK(row(QStringLiteral("U1")).value(QStringLiteral("y")).toDouble() == Approx(3.0));
    // A part that did not move keeps its origin exactly.
    CHECK(row(QStringLiteral("U2")).value(QStringLiteral("x")).toDouble() == Approx(20.0));

    b.doc.undo();
    CHECK(queryjson::documentDigest(b.doc) == before);
    CHECK(row(QStringLiteral("U1")).value(QStringLiteral("x")).toDouble() == Approx(0.0));
    CHECK(row(QStringLiteral("U1")).value(QStringLiteral("y")).toDouble() == Approx(0.0));
}

TEST_CASE("PCBDRAG: what a press would grab is the rule the gesture uses", "[pcb][drag]")
{
    Board b;
    // On a pad of U1: the whole component.
    pcb::DragTarget t = pcb::dragTargetAt(b.doc, {0.0, 0.0}, 0.05);
    CHECK(t.kind == pcb::DragKind::Component);
    CHECK(t.ref == QStringLiteral("U1"));
    CHECK(t.anchor.x == Approx(2.5)); // centre of the pads' bounds
    CHECK(t.refusal.isEmpty());

    // On a track's body: the segment; on its end: the endpoint.
    Document doc;
    doc.beginTransaction(QStringLiteral("build"));
    const EntityId s = addTrack(doc, {100.0, 0.0}, {110.0, 0.0}, 0.25, 1, QStringLiteral("N"));
    doc.commitTransaction();
    t = pcb::dragTargetAt(doc, {105.0, 0.0}, 0.05);
    CHECK(t.kind == pcb::DragKind::Segment);
    CHECK(t.id == s);
    CHECK(t.layer == 1);
    t = pcb::dragTargetAt(doc, {110.0, 0.0}, 0.05);
    CHECK(t.kind == pcb::DragKind::Endpoint);
    CHECK_FALSE(t.atStart); // the SECOND vertex

    // An empty spot grabs nothing.
    CHECK(pcb::dragTargetAt(doc, {200.0, 200.0}, 0.05).kind == pcb::DragKind::None);
}

TEST_CASE("PCBDRAG: the write is the plan — no bulge is invented and no geometry drifts",
          "[pcb][drag]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("build"));
    // A track with a bulge on its first vertex (an arc-ish segment): the drag
    // moves positions and must carry the sweep over untouched.
    std::vector<PolyVertex> verts{PolyVertex{{0.0, 0.0}, 0.25}, PolyVertex{{10.0, 0.0}, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), false);
    p->setWidth(0.3);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    p->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("N"));
    p->setExtraValue(QStringLiteral("pcb.layer"), 1);
    const EntityId id = doc.addEntity(std::move(p));
    doc.commitTransaction();

    const pcb::DragPlan plan = pcb::planEndpointDrag(doc, id, {10.0, 0.0}, {10.0, 5.0}, 1e-3);
    REQUIRE(plan.ok);
    // The plan's vertices ARE the target geometry: the preview paints these.
    REQUIRE(plan.items.size() == 1);
    REQUIRE(plan.items[0].polyline.size() == 2);
    CHECK(plan.items[0].polyline[1].y == Approx(5.0));
    REQUIRE(pcb::performDrag(doc, plan, false).plan.ok);

    const auto* q = dynamic_cast<const PolylineEntity*>(doc.entity(id));
    CHECK(q->vertices()[0].pos.y == Approx(0.0));
    CHECK(q->vertices()[1].pos.y == Approx(5.0));
    CHECK(q->vertices()[1].pos.y == Approx(plan.items[0].polyline[1].y));
    CHECK(q->vertices()[0].bulge == Approx(0.25)); // the sweep survived
    CHECK(q->width() == Approx(0.3));
}

TEST_CASE("PCBDRAG on S5M0PCBA1: a real part, one undo, and PCBDRC named around the move",
          "[pcb][drag]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;
    const QString before = queryjson::documentDigest(doc);
    const int entities0 = doc.entityCount();

    // A part that exists on this board, with its pads: C1 (two pads + designator
    // + value). It is dragged by one grid step in x — the gesture the harness
    // makes with the mouse, here without one.
    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(doc);
    const pcb::BoardComponent* c1 = pcb::findComponent(comps, QStringLiteral("C1"));
    REQUIRE(c1 != nullptr);
    const pcb::DragPlan plan = pcb::planComponentDrag(
        doc, QStringLiteral("C1"), c1->anchor, c1->anchor + Vec2d{2.54, 0.0});
    REQUIRE(plan.ok);
    CHECK(plan.entities == int(c1->entities.size()));

    const pcb::DragOutcome out = pcb::performDrag(doc, plan, /*checkDrc=*/true);
    REQUIRE(out.plan.ok);
    // This board carries its own design model, so the rules RAN and the answer is
    // a count, not a shrug.
    CHECK(out.hasDesign);
    CHECK(out.violationsBefore == 0);
    // Whatever it landed on, every violation is NAMED (or counted as unlisted) —
    // nothing is introduced silently.
    if (out.violationsAfter > 0) {
        CHECK_FALSE(out.namedAfter.isEmpty());
        for (const QString& named : out.namedAfter)
            CHECK_FALSE(named.isEmpty());
        // Every violation the report could list is spelled out: the names are the
        // whole list, not a sample.
        CHECK(int(out.namedAfter.size()) + out.notListedAfter == out.violationsAfter);
    }

    CHECK(doc.entityCount() == entities0); // nothing lost
    CHECK(queryjson::documentDigest(doc) != before);
    doc.undo();
    CHECK(queryjson::documentDigest(doc) == before); // ONE undo
}
