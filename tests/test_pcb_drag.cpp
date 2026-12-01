#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <algorithm>
#include <map>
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
#include "pcb/Route.h"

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

TEST_CASE("PCBDRAG: an END that would tear the net is REFUSED by name, and the copper stays",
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
    const QString before = queryjson::documentDigest(doc);
    const uint64_t state0 = doc.stateId();

    const pcb::DragPlan plan = pcb::planEndpointDrag(doc, t1, {10.0, 0.0}, {12.0, 1.0}, 1e-3);
    REQUIRE(plan.ok); // the PLAN is legal: t1 and t2 both bend with the hand
    CHECK(plan.entities == 2);
    CHECK(plan.dragged == 1);
    // What cannot follow is NAMED in the plan, and the plan says what the release
    // will do about it.
    CHECK(plan.anchors.size() == 1);
    CHECK(plan.anchors.at(0).contains(QStringLiteral("via at (10.000, 0.000)")));
    CHECK(plan.notes.join(QLatin1Char(' ')).contains(QStringLiteral("REFUSES")));

    // The RELEASE measures the net (pcb::trackNodeAt + the net's own ratsnest) and
    // rolls the whole move back: the via would be stranded, so NetA would need a
    // connection it does not need now. Nothing is written.
    const pcb::DragOutcome out = pcb::performDrag(doc, plan, false);
    CHECK_FALSE(out.plan.ok);
    CHECK(out.join.ran);
    CHECK(out.join.refused);
    CHECK(out.join.net == QStringLiteral("NetA"));
    CHECK(out.join.islandsBefore == 1);
    CHECK(out.join.islandsAfter == 2);
    CHECK(out.plan.error.contains(QStringLiteral("refused")));
    CHECK(out.plan.error.contains(QStringLiteral("NetA")));
    CHECK(out.plan.error.contains(QStringLiteral("via at (10.000, 0.000)")));
    CHECK(out.plan.error.contains(QStringLiteral("1 island(s) before, 2 after")));

    // Never half a gesture: the geometry, the digest and the journal are untouched.
    const auto* p1 = dynamic_cast<const PolylineEntity*>(doc.entity(t1));
    const auto* p2 = dynamic_cast<const PolylineEntity*>(doc.entity(t2));
    const auto* p3 = dynamic_cast<const PolylineEntity*>(doc.entity(t3));
    REQUIRE(p1);
    REQUIRE(p2);
    REQUIRE(p3);
    CHECK(p1->vertices()[1].pos.x == Approx(10.0));
    CHECK(p2->vertices()[0].pos.x == Approx(10.0));
    CHECK(p3->vertices()[0].pos.x == Approx(10.0)); // another net: never followed
    CHECK(queryjson::documentDigest(doc) == before);
    CHECK(doc.stateId() == state0);
    CHECK_FALSE(doc.inTransaction());

    // The typed face is the escape hatch and says the same thing: `PCBTRACKMOVE`
    // carries the tracks that can follow and NAMES the anchor it leaves behind.
    pcb::MoveReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKMOVE"));
        rep = pcb::moveTrackEnd(doc, t1, {10.0, 0.0}, {12.0, 1.0}, 1e-3,
                                QStringLiteral("NetA"), 1);
        CHECK(rep.ok);
        CHECK(rep.moved == 2);
        tx.commit();
    }
    REQUIRE(doc.entity(t1) != nullptr);
    CHECK(dynamic_cast<const PolylineEntity*>(doc.entity(t1))->vertices()[1].pos.x == Approx(12.0));
    // The anchor is named rather than silently left: it is what stays at the node.
    CHECK(rep.warnings.size() == 1);
    CHECK(rep.warnings.at(0).contains(QStringLiteral("via at (10.000, 0.000)")));
}

TEST_CASE("PCBDRAG: an END that keeps the net joined is WRITTEN, and one undo puts it back",
          "[pcb][drag]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("build"));
    // Two tracks of one net meeting at a bend, and no copper of that net that
    // cannot follow: the stretch is legal and lands.
    const EntityId t1 = addTrack(doc, {0.0, 0.0}, {10.0, 0.0}, 0.25, 1, QStringLiteral("NetA"));
    const EntityId t2 = addTrack(doc, {10.0, 0.0}, {10.0, 10.0}, 0.25, 1, QStringLiteral("NetA"));
    // A pad of ANOTHER net nearby: it is not an anchor of NetA and must not matter.
    addCirclePad(doc, {0.0, 20.0}, 1.0, 1, QStringLiteral("NetB"), QStringLiteral("U1"),
                 QStringLiteral("1"));
    doc.commitTransaction();
    const QString before = queryjson::documentDigest(doc);

    const pcb::DragPlan plan = pcb::planEndpointDrag(doc, t1, {10.0, 0.0}, {12.0, 1.0}, 1e-3);
    REQUIRE(plan.ok);
    CHECK(plan.anchors.isEmpty());
    CHECK(plan.entities == 2);

    const pcb::DragOutcome out = pcb::performDrag(doc, plan, false);
    REQUIRE(out.plan.ok);
    CHECK(out.join.ran);
    CHECK_FALSE(out.join.refused);
    CHECK(out.join.islandsBefore == 1);
    CHECK(out.join.islandsAfter == 1); // still ONE island: the net did not come apart
    CHECK(out.join.edgesAfter == 0);

    const auto* p1 = dynamic_cast<const PolylineEntity*>(doc.entity(t1));
    const auto* p2 = dynamic_cast<const PolylineEntity*>(doc.entity(t2));
    CHECK(p1->vertices()[1].pos.x == Approx(12.0));
    CHECK(p1->vertices()[1].pos.y == Approx(1.0));
    CHECK(p2->vertices()[0].pos.x == Approx(12.0));
    CHECK(p2->vertices()[0].pos.y == Approx(1.0));
    // The far ends did not move: a bend, not a translation.
    CHECK(p1->vertices()[0].pos.x == Approx(0.0));
    CHECK(p2->vertices()[1].pos.y == Approx(10.0));

    // One gesture, one undo.
    CHECK(queryjson::documentDigest(doc) != before);
    doc.undo();
    CHECK(queryjson::documentDigest(doc) == before);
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

// ---------------------------------------------------------------- PCB-UX2
//
// The card that follows A3 asked for the hand's gesture to STRETCH the attached
// copper, on the SAME propagation rule as `PCBTRACKMOVE` rather than a second
// implementation, and for a NAMED refusal instead of a torn net.
//
// So this case is a CENSUS of the reference board, not a pinned example: every
// straight track end is asked what the rule says about it, and the two faces —
// `moveTrackEnd` (the typed command) and `planEndpointDrag` (the gesture) — must
// carry the SAME followers. A rule that drifts between the two is the defect the
// card named.

TEST_CASE("PCBUX2 on S5M0PCBA1: one node rule, and both faces carry the same followers",
          "[pcb][drag][board]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;

    // THE node tolerance, the one the rule itself uses (pcb/Route.h): the board's own
    // file quantum — never the click tolerance.
    const double tol = pcb::kTrackNodeToleranceMm;
    int ends = 0;
    int stretching = 0;
    int anchored = 0;
    int both = 0;
    int sameFollowers = 0;
    int compared = 0;
    int sampledCommands = 0;

    const QString before = queryjson::documentDigest(doc);
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const auto* p = dynamic_cast<const PolylineEntity*>(e);
        if (!p || p->vertices().size() != 2)
            continue;
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        const QString net = e->extra().value(QStringLiteral("pcb.net")).toString();
        const int layer = e->extra().value(QStringLiteral("pcb.layer")).toInt(0);
        for (int k = 0; k < 2; ++k) {
            const Vec2d node = p->vertices()[k].pos;
            const pcb::TrackNode n = pcb::trackNodeAt(doc, node, net, layer, tol, id);
            ends += 1;
            if (!n.followers.empty() && n.anchors.empty())
                stretching += 1;
            if (n.followers.empty() && !n.anchors.empty())
                anchored += 1;
            if (!n.followers.empty() && !n.anchors.empty())
                both += 1;

            // The gesture asks the same function: its plan is the track itself plus
            // exactly those followers, and it carries every anchor by name.
            const pcb::DragPlan plan =
                pcb::planEndpointDrag(doc, id, node, node + Vec2d{0.0, 1e-2}, tol);
            if (!plan.ok) {
                CHECK(plan.error.contains(QStringLiteral("no end")));
                continue;
            }
            compared += 1;
            CHECK(int(plan.items.size()) == 1 + int(n.followers.size()));
            CHECK(int(plan.anchors.size()) == int(n.anchors.size()));
            bool same = true;
            for (size_t i = 0; i < n.followers.size(); ++i)
                same = same && plan.items[i + 1].id == n.followers[i];
            sameFollowers += same ? 1 : 0;

            // A sampled end is also replayed through the TYPED command, inside a
            // transaction that is rolled back: same ids, same count.
            if (sampledCommands < 24 && (compared % 37) == 0) {
                sampledCommands += 1;
                doc.beginTransaction(QStringLiteral("census"));
                const pcb::MoveReport rep = pcb::moveTrackEnd(
                    doc, id, node, node + Vec2d{0.0, 1e-2}, tol, net, layer);
                CHECK(rep.ok);
                CHECK(int(rep.ids.size()) == 1 + int(n.followers.size()));
                CHECK(int(rep.warnings.size()) == int(n.anchors.size()));
                doc.rollbackTransaction();
            }
        }
    }

    CHECK(ends > 1000); // the census saw the board, not an empty document
    CHECK(compared == ends);
    CHECK(sameFollowers == compared); // the two faces never disagree
    CHECK(stretching > 0);
    CHECK(anchored > 0);
    INFO("S5M0PCBA1: " << ends << " track ends; " << stretching << " stretch only, " << anchored
                       << " anchored only, " << both << " both; " << sampledCommands
                       << " replayed through PCBTRACKMOVE");

    // A rollback inside the loop must have left the board exactly as it was.
    CHECK(queryjson::documentDigest(doc) == before);
}

// PCB-UX2 — THE INVARIANT, over the whole board rather than one pinned node: for
// every press that arms an END drag, the release either WRITES it and leaves the
// net in ONE island, or REFUSES it by name and writes nothing. No third outcome.
//
// It is a `[.proof]` case because it is a sweep, not a gate: each armable end
// costs the net's own ratsnest before and after (the guard's price), so the run
// is seconds, not milliseconds. Excluded from the default suite; run it with
// `vikicad-tests "[.proof]"`.
TEST_CASE("PCBUX2 proof on S5M0PCBA1: no END gesture tears a net silently", "[pcb][drag][.proof]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;

    const double tol = 6.0 / 8.7; // the canvas's 6 px at the fitted zoom, in mm
    const QString before = queryjson::documentDigest(doc);
    int armable = 0;
    int written = 0;
    int refused = 0;
    int notArmed = 0;
    QStringList refusedAt;

    // The list is built FIRST (arming does not mutate), then each armed end is
    // asked to perform the gesture inside the document, and undone.
    std::vector<std::pair<EntityId, Vec2d>> ends;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        const auto* p = e ? dynamic_cast<const PolylineEntity*>(e) : nullptr;
        if (!p || p->vertices().size() != 2)
            continue;
        for (int k = 0; k < 2; ++k)
            ends.emplace_back(id, p->vertices()[k].pos);
    }
    for (const auto& [id, node] : ends) {
        if (pcb::dragTargetAt(doc, node, tol).kind != pcb::DragKind::Endpoint) {
            notArmed += 1;
            continue;
        }
        armable += 1;
        const pcb::DragPlan plan =
            pcb::planEndpointDrag(doc, id, node, node + Vec2d{0.25, 0.0}, tol);
        if (!plan.ok) {
            // A plan that cannot even be made (a masked or odd end) writes nothing.
            refused += 1;
            refusedAt << QStringLiteral("%1, %2 (plan)").arg(node.x, 0, 'f', 3).arg(node.y, 0, 'f', 3);
            continue;
        }
        const pcb::DragOutcome out = pcb::performDrag(doc, plan, /*checkDrc=*/false);
        if (out.plan.ok) {
            written += 1;
            // The written gesture left the net in one island — that is the card. A
            // net-LESS drawing (the importer's artwork tracks) has nothing to keep
            // joined and says so by not running the guard at all.
            if (!plan.net.isEmpty()) {
                CHECK(out.join.ran);
                CHECK(out.join.islandsAfter <= out.join.islandsBefore);
            } else {
                CHECK_FALSE(out.join.ran);
            }
            doc.undo();
        } else {
            refused += 1;
            // A refusal names its object and its rule, and it left the board alone.
            CHECK(out.plan.error.startsWith(QStringLiteral("refused")));
            CHECK(out.join.refused);
            CHECK(out.plan.error.contains(QStringLiteral("island(s) before")));
            refusedAt << QStringLiteral("%1, %2 → %3")
                             .arg(node.x, 0, 'f', 3)
                             .arg(node.y, 0, 'f', 3)
                             .arg(plan.net);
            CHECK(queryjson::documentDigest(doc) == before);
        }
    }
    QString census = QStringLiteral("S5M0PCBA1 END census: %1 armable, %2 written, %3 refused, "
                                     "%4 not armed as an end")
                         .arg(armable)
                         .arg(written)
                         .arg(refused)
                         .arg(notArmed);
    if (!refusedAt.isEmpty())
        census += QStringLiteral(" — refused at: ") + refusedAt.join(QStringLiteral(" | "));
    INFO(census.toStdString());
    CHECK(armable > 0);
    CHECK(written > 0);
    CHECK(queryjson::documentDigest(doc) == before);
}

// PCB-20 — TWO CLAIMS ON ONE POINT. A track end almost always lands inside a pad,
// and the pad wins the pick (render/HitTest.h rule 2, which is what lets a click
// light a pad's net). The DRAG inherited that answer and moved the PART, leaving
// the copper torn — the gesture the practitioner wanted was unreachable exactly
// where it is most useful.
//
// The arbitration is EXPLICIT: DragIntent::Select is the click's answer, byte for
// byte what it was; DragIntent::StretchEnd is Shift. Whichever one a press arms,
// the OTHER claim is NAMED on the target, so a report can say where the end is and
// what grabs it. What is asserted here:
//
//   * a press on a pad a net ends on answers the PART and names the END;
//   * the same press with StretchEnd arms the END, with its net and its node;
//   * a press with no end in reach answers the same thing either way (the modifier
//     never takes anything away);
//   * on the reference board, the three pads the issue measured behave that way,
//     and the stretch that was impossible there writes, keeps the net joined and
//     costs one undo;
//   * over the whole board, EVERY net-carrying end is armable with StretchEnd and
//     nothing Select armed is lost.
TEST_CASE("PCB20: a track end inside a pad — the click takes the pad, Shift takes the end",
          "[pcb][drag][pcb20]")
{
    Board b;
    b.doc.beginTransaction(QStringLiteral("route"));
    // NetA ends at U1.1's centre (0,0) and runs away to the left; NetB is untouched.
    const EntityId track = addTrack(b.doc, {0.0, 0.0}, {-10.0, 0.0}, 0.25, 1,
                                    QStringLiteral("NetA"));
    b.doc.commitTransaction();
    const QString before = queryjson::documentDigest(b.doc);
    const double tol = 0.05;

    // (1) the CLICK's answer: the part — and the end it set aside, named.
    pcb::DragTarget t = pcb::dragTargetAt(b.doc, {0.0, 0.0}, tol);
    CHECK(t.kind == pcb::DragKind::Component);
    CHECK(t.ref == QStringLiteral("U1"));
    REQUIRE(t.stretch.valid());
    CHECK(t.stretch.id == track);
    CHECK(t.stretch.net == QStringLiteral("NetA"));
    CHECK(t.stretch.node.x == Approx(0.0));
    CHECK(t.stretch.node.y == Approx(0.0));
    CHECK(t.stretch.atStart); // the track's FIRST vertex
    CHECK(t.stretch.layer == 1);

    // (2) Shift: the END, whatever covers it.
    t = pcb::dragTargetAt(b.doc, {0.0, 0.0}, tol, pcb::DragIntent::StretchEnd);
    CHECK(t.kind == pcb::DragKind::Endpoint);
    CHECK(t.id == track);
    CHECK(t.net == QStringLiteral("NetA"));
    CHECK(t.anchor.x == Approx(0.0));
    CHECK(t.atStart);
    CHECK_FALSE(t.stretch.valid()); // nothing set aside: this press IS the end

    // (3) the modifier takes nothing away. U1.2 (5,0) has no track on it, and the
    // middle of the track is a segment: both intents answer as they always did.
    for (const pcb::DragIntent intent :
         {pcb::DragIntent::Select, pcb::DragIntent::StretchEnd}) {
        const pcb::DragTarget pad = pcb::dragTargetAt(b.doc, {5.0, 0.0}, tol, intent);
        CHECK(pad.kind == pcb::DragKind::Component);
        CHECK(pad.ref == QStringLiteral("U1"));
        CHECK_FALSE(pad.stretch.valid());

        const pcb::DragTarget body = pcb::dragTargetAt(b.doc, {-5.0, 0.0}, tol, intent);
        CHECK(body.kind == pcb::DragKind::Segment);
        CHECK(body.id == track);

        const pcb::DragTarget nowhere = pcb::dragTargetAt(b.doc, {40.0, 40.0}, tol, intent);
        CHECK(nowhere.kind == pcb::DragKind::None);
    }

    // (4) nothing above wrote: arming is a question, not a mutation.
    CHECK(queryjson::documentDigest(b.doc) == before);

    // (5) the gesture the Shift press arms is the one PCBDRAG END writes.
    // Inside the pad (r = 0.5) the stretch keeps the copper joined and is written;
    // outside it the net would come apart on the pad, and the join guard REFUSES it
    // by name and writes nothing — the arbitration never trades one tear for another.
    const pcb::DragPlan inside =
        pcb::planEndpointDrag(b.doc, track, {0.0, 0.0}, {0.0, 0.25}, tol);
    REQUIRE(inside.ok);
    const pcb::DragOutcome written = pcb::performDrag(b.doc, inside, false);
    REQUIRE(written.plan.ok);
    CHECK(written.join.ran);
    CHECK(written.join.islandsAfter == written.join.islandsBefore);
    b.doc.undo();
    CHECK(queryjson::documentDigest(b.doc) == before);

    const pcb::DragPlan plan = pcb::planEndpointDrag(b.doc, track, {0.0, 0.0}, {0.0, 2.0}, tol);
    REQUIRE(plan.ok);
    const pcb::DragOutcome out = pcb::performDrag(b.doc, plan, false);
    CHECK_FALSE(out.plan.ok);
    CHECK(out.plan.error.startsWith(QStringLiteral("refused")));
    CHECK(out.join.refused);
    // A refusal writes NOTHING: the board is already back, and undoing would go one
    // step too far (that is the difference between "refused" and "written").
    CHECK(queryjson::documentDigest(b.doc) == before);
}

TEST_CASE("PCB20 on S5M0PCBA1: the three pads the issue measured", "[pcb][drag][pcb20]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;

    // Two tolerances, because the issue's three lines were measured at a TIGHTER one
    // than the canvas uses, and the difference is worth pinning down:
    //   tight (0.1 mm, the headless default): only the pad is in reach, so the press
    //     answers the PART — the three lines quoted by the issue, reproduced here;
    //   canvas (6 px at 8.7 px/mm): the pick also reaches the silkscreen legend and
    //     the copper that crosses the point, so the press can answer a text or a
    //     segment instead. What must hold there is the CLAIM, not the winner.
    const double tight = 0.1;
    const double canvas = 6.0 / 8.7;
    struct Case {
        const char* ref;
        double x, y;
    };
    // The three presses quoted by the issue, verbatim.
    const Case cases[] = {{"R116", 141.900, 50.650},
                          {"R101", 164.925, 49.250},
                          {"C118", 166.250, 46.300}};
    for (const Case& c : cases) {
        const Vec2d p{c.x, c.y};
        // (a) the issue's own measurement, at the tolerance that produces it.
        const pcb::DragTarget sel = pcb::dragTargetAt(doc, p, tight);
        INFO(QStringLiteral("%1 at (%2, %3): click arms %4")
                 .arg(QString::fromLatin1(c.ref))
                 .arg(c.x)
                 .arg(c.y)
                 .arg(QLatin1String(pcb::dragKindName(sel.kind)))
                 .toStdString());
        CHECK(sel.kind == pcb::DragKind::Component);
        CHECK(sel.ref == QString::fromLatin1(c.ref));
        // The end the pad took is NAMED, with its net and its node.
        REQUIRE(sel.stretch.valid());
        CHECK_FALSE(sel.stretch.net.isEmpty());
        CHECK((sel.stretch.node - p).length() <= tight);

        // (b) at the canvas's own tolerance the winner can be a text or a segment;
        // the END must still be what Shift arms, and the same one either way.
        const pcb::DragTarget selCanvas = pcb::dragTargetAt(doc, p, canvas);
        const pcb::DragTarget stretch =
            pcb::dragTargetAt(doc, p, canvas, pcb::DragIntent::StretchEnd);
        CHECK(stretch.kind == pcb::DragKind::Endpoint);
        CHECK(stretch.id == sel.stretch.id);
        CHECK(stretch.net == sel.stretch.net);
        CHECK(stretch.atStart == sel.stretch.atStart);
        // Whatever the click took, the other claim was named on it.
        if (selCanvas.kind != pcb::DragKind::Endpoint)
            CHECK(selCanvas.stretch.valid());
    }

    // The gesture the issue could not arm: R101's pad, the MCLR end inside it,
    // stretched 0.2 mm along the track. It writes, the net stays in one island, and
    // one undo puts the board back.
    const QString before = queryjson::documentDigest(doc);
    const Vec2d node{164.925, 49.250};
    const pcb::DragTarget armed =
        pcb::dragTargetAt(doc, node, canvas, pcb::DragIntent::StretchEnd);
    REQUIRE(armed.kind == pcb::DragKind::Endpoint);
    CHECK(armed.net == QStringLiteral("MCLR"));
    const pcb::DragPlan plan =
        pcb::planEndpointDrag(doc, armed.id, node, node + Vec2d{0.2, 0.0}, canvas);
    REQUIRE(plan.ok);
    const pcb::DragOutcome out = pcb::performDrag(doc, plan, false);
    REQUIRE(out.plan.ok);
    CHECK(out.plan.entities >= 2); // the track and the neighbour that follows it
    CHECK(out.join.ran);
    CHECK(out.join.islandsBefore == 1);
    CHECK(out.join.islandsAfter == 1);
    CHECK(queryjson::documentDigest(doc) != before);
    doc.undo();
    CHECK(queryjson::documentDigest(doc) == before);
}

// PCB-20 — THE CENSUS, over the whole board: how many net-carrying track ends a
// press can arm, before and after. It is a `[.proof]` case because it asks the
// whole board twice; excluded from the default suite.
TEST_CASE("PCB20 proof on S5M0PCBA1: every net-carrying end is armable, none is lost",
          "[pcb][drag][pcb20][.proof]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    const Document& doc = *imp.document;
    const double tol = 6.0 / 8.7;

    // Every DISTINCT end of a net-carrying straight track (a corner is one point).
    std::vector<Vec2d> ends;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        const auto* p = e ? dynamic_cast<const PolylineEntity*>(e) : nullptr;
        if (!p || p->vertices().size() != 2)
            continue;
        if (e->extra().value(QStringLiteral("pcb.net")).toString().isEmpty())
            continue;
        for (int k = 0; k < 2; ++k) {
            const Vec2d v = p->vertices()[size_t(k)].pos;
            const bool seen = std::any_of(ends.begin(), ends.end(), [&](const Vec2d& q) {
                return (q - v).length() <= 1e-6;
            });
            if (!seen)
                ends.push_back(v);
        }
    }
    REQUIRE(ends.size() > 100);

    int armedByClick = 0;
    int armedByShift = 0;
    int lost = 0;
    int namedElsewhere = 0;
    // WHO took the press when the end did not: the issue blames the pad, and the
    // count says how much of the gap that is. Three buckets, because a report needs
    // a number a reader can act on, not 48 designators.
    std::map<QString, int> takenBy;
    for (const Vec2d& v : ends) {
        const pcb::DragTarget sel = pcb::dragTargetAt(doc, v, tol);
        const pcb::DragTarget str =
            pcb::dragTargetAt(doc, v, tol, pcb::DragIntent::StretchEnd);
        const bool a = sel.kind == pcb::DragKind::Endpoint;
        const bool s = str.kind == pcb::DragKind::Endpoint;
        armedByClick += a ? 1 : 0;
        armedByShift += s ? 1 : 0;
        if (a && !s)
            lost += 1;
        if (!a) {
            const QString who = sel.kind == pcb::DragKind::Component
                                     ? QStringLiteral("a pad or a part's silk")
                                     : sel.kind == pcb::DragKind::Segment
                                           ? QStringLiteral("another segment")
                                           : QStringLiteral("nothing (a pour, a text "
                                                            "box, or a refusal)");
            takenBy[who] += 1;
        }
        // Where the click armed something else, the end is still NAMED on the target.
        if (!a && sel.stretch.valid())
            namedElsewhere += 1;
    }
    QStringList breakdown;
    for (const auto& [k, n] : takenBy)
        breakdown << QStringLiteral("%1 (%2)").arg(k).arg(n);
    INFO(QStringLiteral("S5M0PCBA1 stretch census: %1 distinct net-carrying ends, "
                        "%2 armable by the click, %3 by Shift, %4 lost, "
                        "%5 named on a click that armed something else; "
                        "the click took: %6")
             .arg(ends.size())
             .arg(armedByClick)
             .arg(armedByShift)
             .arg(lost)
             .arg(namedElsewhere)
             .arg(breakdown.join(QStringLiteral(", ")))
             .toStdString());
    CHECK(armedByShift == int(ends.size())); // every one of them
    CHECK(lost == 0);                        // and nothing the click armed is lost
    CHECK(armedByClick < int(ends.size())); // the gap this card is about
    CHECK(namedElsewhere == int(ends.size()) - armedByClick);
}
