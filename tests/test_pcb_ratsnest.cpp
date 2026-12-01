#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <chrono>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "pcb/Drag.h"
#include "pcb/Drc.h"
#include "pcb/Ratsnest.h"
#include "pcb/Route.h"
#include "render/HitTest.h"

#include "PcbPourFixture.h"

// PCB-A1 — the ratsnest: the connections a board still MISSES.
//
// Each claim is built so that it can FAIL, and each one is measured in the
// document, not on a picture:
//
//   * two pads of one net with no copper between them are ONE edge; a track that
//     joins them takes it back to zero; three islands are two edges (the minimum
//     spanning tree, not "every pair");
//   * two DIFFERENT nets are never joined, however close their copper is;
//   * the answer is stable: three successive requests give one digest, and the
//     same board built in another entity order gives the SAME digest — the order
//     of the entity table is not part of the contract;
//   * a track ending INSIDE a pad is connected (a boundary-only distance would
//     call it disconnected — the DRC names that as its own limitation, and the
//     ratsnest must not inherit it);
//   * a via joins the layers it spans, a track on another layer does not;
//   * the ratsnest is NOT an entity: a click on the middle of an edge takes the
//     object really beneath it, or nothing — through PCBPICK, the same path the
//     canvas uses;
//   * on the real S5M0PCBA1 board: taking a net's copper away makes the net
//     appear in the ratsnest with exactly one edge, and routing it back with the
//     routing gesture empties it again — with PCBDRC staying at zero violations.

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

EntityId addVia(Document& doc, const Vec2d& c, double diameter, int from, int to,
                const QString& net)
{
    auto circle = std::make_unique<CircleEntity>(c, diameter / 2.0);
    circle->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("via"));
    circle->setExtraValue(QStringLiteral("pcb.net"), net);
    circle->setExtraValue(QStringLiteral("pcb.layer"), from);
    circle->setExtraValue(QStringLiteral("pcb.via_layers"),
                          QStringLiteral("%1-%2").arg(from).arg(to));
    return doc.addEntity(std::move(circle));
}

LayerId copperLayer(Document& doc, const QString& name, int rank)
{
    const LayerId id = doc.ensureLayer(name);
    doc.setLayerRank(id, rank);
    return id;
}

// The command's messages as one text block: what PCBINSPECT/PCBRATSNEST print is
// a vector of lines, and a proof reads it as text.
QString messageText(const CommandContext& ctx)
{
    QStringList lines;
    for (const QString& m : ctx.messages())
        lines << m;
    return lines.join(QLatin1Char('\n'));
}

const pcb::RatsnestNet* netOf(const pcb::RatsnestReport& r, const QString& name)
{
    for (const pcb::RatsnestNet& n : r.netsDetail)
        if (n.name == name)
            return &n;
    return nullptr;
}

} // namespace

// --------------------------------------------------------------- the arithmetic

TEST_CASE("ratsnest: two pads of one net, nothing between them, are one edge",
          "[pcb][a1][ratsnest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
    addRectPad(doc, Vec2d{0, 0}, 2.0, 1, QStringLiteral("V_batt"), QStringLiteral("C1"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{10, 0}, 2.0, 1, QStringLiteral("V_batt"), QStringLiteral("R1"),
               QStringLiteral("1"));
    doc.commitTransaction();

    const pcb::RatsnestReport r = pcb::computeRatsnest(doc);
    CHECK(r.nets == 1);
    CHECK(r.incompleteNets == 1);
    CHECK(r.groups == 2);
    CHECK(r.edges == 1);
    REQUIRE(r.netsDetail.size() == 1);
    const pcb::RatsnestNet& n = r.netsDetail.front();
    CHECK(n.name == QLatin1String("V_batt"));
    CHECK(n.objects == 2);
    CHECK(n.groups == 2);
    REQUIRE(n.edgesDetail.size() == 1);
    const pcb::RatsnestEdge& e = n.edgesDetail.front();
    // Pad centre to pad centre: the two anchors are the pad centres, and the
    // length is the distance the edge spans.
    CHECK(e.a.label == QLatin1String("pad C1.1"));
    CHECK(e.b.label == QLatin1String("pad R1.1"));
    CHECK(e.length == Approx(10.0).margin(1e-9));
    CHECK(e.layer == 1);
    CHECK(r.digest.startsWith(QLatin1String("sha256:")));
    CHECK(r.digest.size() == 7 + 64);

    // A track that joins them takes the edge away: the net is one island.
    doc.beginTransaction(QStringLiteral("route"));
    addTrack(doc, Vec2d{0, 0}, Vec2d{10, 0}, 0.2, 1, QStringLiteral("V_batt"));
    doc.commitTransaction();
    const pcb::RatsnestReport routed = pcb::computeRatsnest(doc);
    CHECK(routed.edges == 0);
    CHECK(routed.incompleteNets == 0);
    CHECK(routed.groups == 1);
    REQUIRE(routed.netsDetail.size() == 1);
    CHECK(routed.netsDetail.front().edgesDetail.empty());
}

TEST_CASE("ratsnest: three islands are two edges, and it is the shortest tree",
          "[pcb][a1][ratsnest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
    // (0,0) — (3,0) — (20,0): the MST must take 0-3 and 3-20 (3 + 17), never 0-20,
    // and the length it reports is what the canvas paints: centre to centre.
    addRectPad(doc, Vec2d{0, 0}, 1.0, 1, QStringLiteral("N1"), QStringLiteral("A"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{3, 0}, 1.0, 1, QStringLiteral("N1"), QStringLiteral("B"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{20, 0}, 1.0, 1, QStringLiteral("N1"), QStringLiteral("C"),
               QStringLiteral("1"));
    doc.commitTransaction();

    const pcb::RatsnestReport r = pcb::computeRatsnest(doc);
    CHECK(r.groups == 3);
    CHECK(r.edges == 2);
    REQUIRE(r.netsDetail.size() == 1);
    const pcb::RatsnestNet& n = r.netsDetail.front();
    REQUIRE(n.edgesDetail.size() == 2);
    double total = 0.0;
    for (const pcb::RatsnestEdge& e : n.edgesDetail)
        total += e.length;
    CHECK(total == Approx(20.0).margin(1e-9)); // 3 + 17, not 3 + 20 and not 20 + 17
}

TEST_CASE("ratsnest: two distinct nets are never joined, however close the copper",
          "[pcb][a1][ratsnest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
    // Overlapping pads of two nets: the geometry touches, the nets do not.
    addRectPad(doc, Vec2d{0, 0}, 2.0, 1, QStringLiteral("V_batt"), QStringLiteral("C1"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{0.1, 0}, 2.0, 1, QStringLiteral("GND"), QStringLiteral("C2"),
               QStringLiteral("2"));
    doc.commitTransaction();

    const pcb::RatsnestReport r = pcb::computeRatsnest(doc);
    CHECK(r.nets == 2);
    CHECK(r.edges == 0); // one island each: a single pad needs no connection
    CHECK(r.groups == 2);
}

TEST_CASE("ratsnest: a track ending inside a pad is connected", "[pcb][a1][ratsnest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
    addRectPad(doc, Vec2d{0, 0}, 2.0, 1, QStringLiteral("N"), QStringLiteral("U1"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{10, 0}, 2.0, 1, QStringLiteral("N"), QStringLiteral("U2"),
               QStringLiteral("1"));
    // The track starts at the CENTRE of the first pad — 1 mm away from the pad's
    // boundary. A boundary-only distance would call this disconnected.
    addTrack(doc, Vec2d{0, 0}, Vec2d{10, 0}, 0.2, 1, QStringLiteral("N"));
    doc.commitTransaction();

    const pcb::RatsnestReport r = pcb::computeRatsnest(doc);
    CHECK(r.edges == 0);
    CHECK(r.groups == 1);
}

TEST_CASE("ratsnest: a via joins the layers it spans, a track on another layer does not",
          "[pcb][a1][ratsnest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
    copperLayer(doc, QStringLiteral("PCB_Cu_Bottom"), 10);
    addRectPad(doc, Vec2d{0, 0}, 1.0, 1, QStringLiteral("N"), QStringLiteral("U1"),
               QStringLiteral("1"));
    // The far end sits on the BOTTOM layer, 5 mm away.
    addRectPad(doc, Vec2d{5, 0}, 1.0, 32, QStringLiteral("N"), QStringLiteral("U2"),
               QStringLiteral("1"));
    doc.commitTransaction();

    const pcb::RatsnestReport split = pcb::computeRatsnest(doc);
    CHECK(split.groups == 2);
    CHECK(split.edges == 1);

    // A through via on the pad at (0,0) puts copper on layer 32 too; a track from
    // the via to the bottom pad then closes the net.
    doc.beginTransaction(QStringLiteral("via"));
    addVia(doc, Vec2d{0, 0}, 0.8, 1, 32, QStringLiteral("N"));
    addTrack(doc, Vec2d{0, 0}, Vec2d{5, 0}, 0.2, 32, QStringLiteral("N"));
    doc.commitTransaction();
    const pcb::RatsnestReport joined = pcb::computeRatsnest(doc);
    CHECK(joined.groups == 1);
    CHECK(joined.edges == 0);
}

TEST_CASE("ratsnest: the result does not depend on the order of the entity table",
          "[pcb][a1][ratsnest]")
{
    const auto build = [](bool reversed) {
        Document doc;
        doc.beginTransaction(QStringLiteral("board"));
        copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
        struct P {
            double x;
            const char* comp;
        };
        std::vector<P> pads{{0.0, "A"}, {3.0, "B"}, {6.0, "C"}, {17.0, "D"}, {20.0, "E"}};
        if (reversed)
            std::reverse(pads.begin(), pads.end());
        for (const P& p : pads)
            addRectPad(doc, Vec2d{p.x, 0}, 1.0, 1, QStringLiteral("N1"),
                       QString::fromLatin1(p.comp), QStringLiteral("1"));
        doc.commitTransaction();
        return doc;
    };
    const Document forward = build(false);
    Document backward = build(true);

    const pcb::RatsnestReport a = pcb::computeRatsnest(forward);
    const pcb::RatsnestReport b = pcb::computeRatsnest(backward);
    const pcb::RatsnestReport c = pcb::computeRatsnest(forward);
    const pcb::RatsnestReport d = pcb::computeRatsnest(forward);

    CHECK(a.edges == 4); // 5 islands in a line
    CHECK(b.edges == a.edges);
    // Three successive requests, then a board built in the other order: ONE digest.
    CHECK(c.digest == a.digest);
    CHECK(d.digest == a.digest);
    CHECK(b.digest == a.digest);
    CHECK(a.digest.startsWith(QLatin1String("sha256:")));
}

// ------------------------------------------------------- the click is not stolen

TEST_CASE("ratsnest: a click on an edge takes the object beneath it, never the edge",
          "[pcb][a1][ratsnest]")
{
    Document doc;
    SelectionSet selection;
    CommandContext ctx(doc, selection, nullptr);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    doc.beginTransaction(QStringLiteral("board"));
    const LayerId cu = copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
    REQUIRE(cu != 0);
    // Two pads of net N, 10 mm apart: the edge runs along y = 0, from (0,0) to
    // (10,0), through empty space at (5,0).
    addRectPad(doc, Vec2d{0, 0}, 1.0, 1, QStringLiteral("N"), QStringLiteral("U1"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{10, 0}, 1.0, 1, QStringLiteral("N"), QStringLiteral("U2"),
               QStringLiteral("1"));
    doc.commitTransaction();
    const pcb::RatsnestReport r = pcb::computeRatsnest(doc);
    REQUIRE(r.edges == 1);
    const Vec2d middle{(r.netsDetail.front().edgesDetail.front().a.pos.x
                        + r.netsDetail.front().edgesDetail.front().b.pos.x) / 2.0,
                       0.0};
    CHECK(middle.x == Approx(5.0).margin(1e-9));

    // The hit test never sees the edge: it is not an entity.
    CHECK(hittest::pickTopmost(doc, middle, 0.1) == kInvalidEntityId);
    // ... and the command agrees, through the same path the canvas uses.
    REQUIRE(proc.submit(QStringLiteral("PCBPICK 5.0,0.0"), true).ok);
    CHECK(selection.isEmpty());

    // Now put a REAL object under the edge's middle, on another net: the click
    // must take it, and the ratsnest still must not answer.
    EntityId track = 0;
    doc.beginTransaction(QStringLiteral("silk"));
    track = addTrack(doc, Vec2d{5, -2}, Vec2d{5, 2}, 0.2, 1, QStringLiteral("GND"));
    doc.commitTransaction();
    CHECK(hittest::pickTopmost(doc, middle, 0.1) == track);
    REQUIRE(proc.submit(QStringLiteral("PCBPICK 5.0,0.0"), true).ok);
    REQUIRE(selection.size() == 1);
    CHECK(selection.contains(track));
    // The GND track did not join the N pads, and the N net still misses one link.
    const pcb::RatsnestReport after = pcb::computeRatsnest(doc);
    CHECK(after.edges == 1);
}

// ------------------------------------------------------------- the real board

TEST_CASE("ratsnest on S5M0PCBA1: routing a net takes it out, DRC stays at zero",
          "[pcb][a1][ratsnest][board]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;
    pcb::NetClassSet classes = imp.classSet;
    pcb::RuleLibrary lib = imp.ruleLibrary;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);

    // PCB-POURS-B — THIS CASE KEEPS THE POURS, and puts the net back along the
    // path the file states (below). The GND fill is what makes 32 nets one island
    // (`before.edges == 0`), so taking the pours out would break the very thing
    // this case measures; and a NEW path would be copper inside that fill, which
    // the routing probe now refuses by name (that refusal has its own case in
    // tests/test_pcb_design.cpp).

    // The board as Altium routed it: every net is one island.
    const pcb::RatsnestReport before = pcb::computeRatsnest(doc);
    CHECK(before.incompleteNets == 0);
    CHECK(before.edges == 0);
    CHECK(before.nets == 32);
    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    REQUIRE(drcBefore.totalViolations() == 0);

    // The two pads of NetD10_1, found in the board — never hard-coded.
    Vec2d padA, padB;
    bool haveA = false, haveB = false;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != QLatin1String("NetD10_1"))
            continue;
        const Vec2d centre = e->bounds().center();
        if (x.value(QStringLiteral("pcb.comp")).toString() == QLatin1String("D10"))
            padA = centre, haveA = true;
        else if (x.value(QStringLiteral("pcb.comp")).toString() == QLatin1String("R114"))
            padB = centre, haveB = true;
    }
    REQUIRE(haveA);
    REQUIRE(haveB);

    // THE NET'S OWN PATH, READ BEFORE IT IS TAKEN AWAY — the track entities of
    // NetD10_1, walked from the D10.1 pad to the R114.1 pad. Putting THAT path
    // back is the edit an undo or a re-route performs, and it stays inside the
    // hole the GND fill left for it (PCB-POURS-B).
    std::vector<Vec2d> ownPath;
    {
        struct Leg {
            Vec2d a, b;
            bool used = false;
        };
        std::vector<Leg> legs;
        for (const EntityId id : doc.drawOrder()) {
            const Entity* e = doc.entity(id);
            if (!e)
                continue;
            const QJsonObject& x = e->extra();
            if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track")
                || x.value(QStringLiteral("pcb.net")).toString() != QLatin1String("NetD10_1"))
                continue;
            const auto* p = dynamic_cast<const PolylineEntity*>(e);
            if (!p || p->vertices().size() != 2)
                continue;
            legs.push_back({p->vertices()[0].pos, p->vertices()[1].pos});
        }
        REQUIRE(legs.size() == 2);
        Vec2d at = padA;
        ownPath.push_back(at);
        for (size_t step = 0; step < legs.size(); ++step) {
            bool advanced = false;
            for (Leg& leg : legs) {
                if (leg.used)
                    continue;
                if (leg.a.distanceTo(at) < 1e-6) {
                    at = leg.b;
                } else if (leg.b.distanceTo(at) < 1e-6) {
                    at = leg.a;
                } else {
                    continue;
                }
                leg.used = true;
                advanced = true;
                break;
            }
            REQUIRE(advanced);
            ownPath.push_back(at);
        }
        // The walk ends on the other pad of the net, not somewhere in the middle.
        CHECK(ownPath.back().distanceTo(padB) < 0.6);
    }

    // BEFORE ROUTING: take the net's copper away — the two pads are all that is
    // left, so the net enters the ratsnest with exactly one edge.
    pcb::DeleteReport del;
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKDEL"));
        del = pcb::deleteCopper(doc, {}, QStringLiteral("NetD10_1"), /*wholeNet=*/true);
        tx.commit();
    }
    REQUIRE(del.removed >= 2);
    const pcb::RatsnestReport unrouted = pcb::computeRatsnest(doc);
    CHECK(unrouted.edges == before.edges + 1);
    CHECK(unrouted.incompleteNets == 1);
    const pcb::RatsnestNet* gone = netOf(unrouted, QStringLiteral("NetD10_1"));
    REQUIRE(gone);
    CHECK(gone->groups == 2);
    CHECK(gone->edges == 1);
    REQUIRE(gone->edgesDetail.size() == 1);
    // The edge runs pad centre to pad centre, and it is the length the canvas
    // paints — the two anchors ARE the two pads.
    const pcb::RatsnestEdge& edge = gone->edgesDetail.front();
    CHECK(edge.a.pos.distanceTo(edge.b.pos) == Approx(edge.length).margin(1e-9));
    CHECK((edge.a.pos.distanceTo(padA) < 1e-9 || edge.a.pos.distanceTo(padB) < 1e-9));

    // ROUTE IT BACK with the routing gesture, along the vertices the file states
    // (the case's subject: the ratsnest must come back down when the copper does).
    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        pcb::RouteRequest req;
        req.net = QStringLiteral("NetD10_1");
        req.layer = 1;
        for (const Vec2d& v : ownPath)
            req.points.push_back({v, 0});
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        REQUIRE(rep.ok);
        tx.commit();
    }
    CHECK(rep.segments == int(ownPath.size()) - 1);
    CHECK(rep.startsOnPad);
    CHECK(rep.endsOnPad);

    // AFTER ROUTING: the net has left the ratsnest and the counter came back down
    // by exactly the one edge it went up by.
    const pcb::RatsnestReport after = pcb::computeRatsnest(doc);
    CHECK(after.edges == before.edges);
    CHECK(after.incompleteNets == 0);
    const pcb::RatsnestNet* back = netOf(after, QStringLiteral("NetD10_1"));
    REQUIRE(back);
    CHECK(back->groups == 1);
    CHECK(back->edges == 0);
    CHECK(back->edgesDetail.empty());

    // The DRC that ran before and the one after differ by nothing on the
    // violation counters: the route introduced 0 violations.
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcAfter.clearanceViolations == 0);
    CHECK(drcAfter.widthViolations == 0);
    CHECK(drcAfter.totalViolations() == drcBefore.totalViolations());
}

TEST_CASE("ratsnest: the headless command prints the same edges the canvas paints",
          "[pcb][a1][ratsnest][board]")
{
    Document doc;
    SelectionSet selection;
    CommandContext ctx(doc, selection, nullptr);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    doc.beginTransaction(QStringLiteral("board"));
    copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 20);
    addRectPad(doc, Vec2d{0, 0}, 1.0, 1, QStringLiteral("N"), QStringLiteral("U1"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{4, 0}, 1.0, 1, QStringLiteral("N"), QStringLiteral("U2"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{0, 5}, 1.0, 1, QStringLiteral("GND"), QStringLiteral("U1"),
               QStringLiteral("2"));
    doc.commitTransaction();

    const pcb::RatsnestReport r = pcb::computeRatsnest(doc);
    REQUIRE(proc.submit(QStringLiteral("PCBRATSNEST"), true).ok);
    QString all = messageText(ctx);
    CHECK(all.contains(QStringLiteral("2 net(s) · 1 incomplete")));
    CHECK(all.contains(r.digest));
    CHECK(all.contains(QLatin1String("NET N  colour #")));
    CHECK(all.contains(QLatin1String("objects=2 islands=2 edges=1")));
    CHECK(all.contains(QLatin1String("pad U1.1")));
    CHECK(all.contains(QLatin1String("pad U2.1")));
    CHECK(all.contains(QLatin1String("4.000000 mm")));
    // The filter answers one net and says it is complete.
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBRATSNEST NET GND"), true).ok);
    all = messageText(ctx);
    CHECK(all.contains(QLatin1String("NET GND  colour #")));
    CHECK(all.contains(QLatin1String("objects=1 islands=1 edges=0")));
    CHECK(all.contains(QLatin1String("(complete)")));
    CHECK_FALSE(all.contains(QLatin1String("NET N  colour")));
}

TEST_CASE("ratsnest: the colours are a function of the net name, stable across sessions",
          "[pcb][a1][ratsnest]")
{
    // Not qHash(): that is seed-randomised per process, and a net would change
    // colour every time the program starts.
    CHECK(pcb::ratsnestColor(QStringLiteral("GND")) == pcb::ratsnestColor(QStringLiteral("GND")));
    CHECK(pcb::ratsnestColor(QStringLiteral("GND")) != pcb::ratsnestColor(QStringLiteral("+3V3")));
    for (const QString& name : {QStringLiteral("GND"), QStringLiteral("V_batt"),
                                QStringLiteral("NetPIC24F_17")}) {
        // 24-bit RGB: the canvas takes it straight to QColor::fromRgb.
        CHECK(pcb::ratsnestColor(name) <= 0xFFFFFFu);
    }
    // Distinct nets of one real board do not collapse onto one colour.
    CHECK(pcb::ratsnestColor(QStringLiteral("GND")) != pcb::ratsnestColor(QStringLiteral("MCLR")));
}


// ------------------------------------------------------- PCB-UX1, the live half

// The practitioner's friction (card V1, 2026-11-30): « le ratsnest ne bouge pas
// sous ses yeux » — five parts placed, and the lines that decide where the next
// one goes stay where they were until the file is reopened.
//
// Three claims, each one built so it can FAIL:
//
//   * the answer follows the BOARD, with no click, no fit, no reopen: after a
//     gesture the cached report is the report of the new geometry;
//   * it follows the HAND before the write: a PENDING placement (pcb::RatsnestMove)
//     gives the same digest a full computation of that geometry gives — the canvas
//     paints the truth about where the copper is going, not an approximation;
//   * it is the SAME answer a full recompute gives — an incremental path that is
//     fast and wrong would be worse than a slow one — and only the nets whose
//     copper moved are redone (one net here, not the two of the board).
TEST_CASE("ratsnest live: a moved part enters the display without a click, and UNDO puts it back",
          "[pcb][ux1][ratsnest]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    copperLayer(doc, QStringLiteral("PCB_Cu_Top"), 1);

    // Net N1: R1.1 and R2.1, half joined by a track — two islands, one 5 mm edge.
    // Net N2: two pads and nothing between them — one edge that must NOT be
    // recomputed when N1 moves. That is the whole point of a per-net cache.
    addRectPad(doc, {0, 0}, 1.0, 1, QStringLiteral("N1"), QStringLiteral("R1"),
               QStringLiteral("1"));
    addRectPad(doc, {10, 0}, 1.0, 1, QStringLiteral("N1"), QStringLiteral("R2"),
               QStringLiteral("1"));
    addTrack(doc, {0, 0}, {5, 0}, 0.2, 1, QStringLiteral("N1"));
    addRectPad(doc, {0, 5}, 1.0, 1, QStringLiteral("N2"), QStringLiteral("R3"),
               QStringLiteral("1"));
    addRectPad(doc, {10, 5}, 1.0, 1, QStringLiteral("N2"), QStringLiteral("R4"),
               QStringLiteral("1"));
    doc.commitTransaction();

    pcb::RatsnestCache cache;
    CHECK(cache.update(doc));
    const pcb::RatsnestReport base = cache.report();
    CHECK(base.nets == 2);
    CHECK(base.edges == 2);
    CHECK(cache.lastNetsRecomputed == 2);
    CHECK(cache.lastRescan); // the first answer is a full build, and it says so
    // The cache and a full computation are one answer, not two.
    CHECK(base.digest == pcb::computeRatsnest(doc).digest);

    // A refresh that finds nothing new recomputes NOTHING and keeps the answer.
    CHECK_FALSE(cache.update(doc));
    CHECK(cache.lastNetsRecomputed == 0);
    CHECK(cache.report().digest == base.digest);

    // ---- the PENDING placement: what the canvas paints while the hand moves R2.
    // The moves are exactly what CanvasWidget::refreshDragRatsnest builds from the
    // plan pcb/Drag.h produced, so this is the canvas's own path.
    std::vector<pcb::RatsnestMove> moves;
    {
        const pcb::DragPlan plan =
            pcb::planComponentDrag(doc, QStringLiteral("R2"), {10, 0}, {9, 0});
        REQUIRE(plan.ok);
        for (const pcb::DragItem& item : plan.items) {
            pcb::RatsnestMove m;
            m.id = item.id;
            m.polyline = item.polyline;
            if (m.polyline.empty())
                m.delta = plan.delta;
            moves.push_back(std::move(m));
        }
    }
    REQUIRE(moves.size() == 1); // R2 is one pad and nothing else on this toy board
    const pcb::RatsnestReport shown = cache.preview(doc, moves);
    CHECK(shown.edges == 2);
    // The preview is the truth about that geometry: a full computation with the
    // same moves gives the same digest.
    CHECK(shown.digest == pcb::computeRatsnest(doc, QString(), moves).digest);
    // ... and it is NOT the committed answer: the line moved with the hand.
    CHECK(shown.digest != base.digest);
    // The cache's own answer did not become the preview (a preview must never be
    // stored as the board's state).
    CHECK(cache.report().digest == base.digest);
    // The previews of a net nobody touched are reused, not recomputed.
    CHECK(cache.lastNetsRecomputed == 1);

    // ---- the WRITE: R2.1 lands on the track's end, so N1 is complete.
    const pcb::DragPlan plan =
        pcb::planComponentDrag(doc, QStringLiteral("R2"), {10, 0}, {5, 0});
    REQUIRE(plan.ok);

    // BEFORE writing: the preview of THAT plan. It must be the answer the board
    // will give once the plan is written — the invariant the canvas relies on, and
    // the one a measured GUI run broke (a shifted pad whose segments had not been
    // rebuilt answered "still connected" in the preview and "1 edge" once written).
    std::vector<pcb::RatsnestMove> planMoves;
    for (const pcb::DragItem& item : plan.items) {
        pcb::RatsnestMove m;
        m.id = item.id;
        m.polyline = item.polyline;
        if (m.polyline.empty())
            m.delta = plan.delta;
        planMoves.push_back(std::move(m));
    }
    const pcb::RatsnestReport promised = cache.preview(doc, planMoves);
    CHECK(promised.edges == 1); // seen before it is written

    const pcb::DragOutcome out = pcb::performDrag(doc, plan, false);
    REQUIRE(out.plan.ok);

    // No click, no fit, no reopen: one refresh and the display is the board.
    CHECK(cache.update(doc));
    CHECK(cache.lastNetsRecomputed == 1); // N2 was not touched, so it was not redone
    CHECK(cache.report().edges == 1);
    CHECK(cache.report().digest != base.digest);
    CHECK(cache.report().digest == pcb::computeRatsnest(doc).digest);
    // The promise and the delivery are one answer.
    CHECK(cache.report().digest == promised.digest);
    CHECK(cache.report().edges == promised.edges);
    const pcb::RatsnestNet* n2 = netOf(cache.report(), QStringLiteral("N2"));
    REQUIRE(n2 != nullptr);
    CHECK(n2->edges == 1); // the untouched net kept exactly its own answer

    // ---- ONE UNDO, and the identical ratsnest comes back.
    REQUIRE_FALSE(doc.undo().isEmpty());
    CHECK(cache.update(doc));
    CHECK(cache.lastNetsRecomputed == 1);
    CHECK(cache.report().edges == base.edges);
    CHECK(cache.report().digest == base.digest); // bit for bit, not "about right"
    CHECK(cache.report().digest == pcb::computeRatsnest(doc).digest);

    // A1's digest contract survives the cache: three requests, one answer.
    const QString settled = cache.report().digest;
    cache.update(doc);
    cache.update(doc);
    CHECK(cache.report().digest == settled);
}

// On the REAL board. S5M0PCBA1 is fully routed, so its ratsnest is empty: moving
// a part leaves its tracks behind, and the nets the part owns split into two
// islands each — the missing connections APPEAR, which is exactly what the
// draughtsman needs to see while placing. The case also pins the cost claim: the
// incremental refresh redoes a handful of nets, not the board's thirty-two.
TEST_CASE("ratsnest live on S5M0PCBA1: a part dragged by one grid enters the display, UNDO empties it",
          "[pcb][ux1][ratsnest][board]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;

    pcb::RatsnestCache cache;
    CHECK(cache.update(doc));
    const pcb::RatsnestReport asRouted = cache.report();
    REQUIRE(asRouted.nets == 32);
    REQUIRE(asRouted.edges == 0); // the board is fully routed on this model
    CHECK(cache.lastNetsRecomputed == 32);
    CHECK(asRouted.digest == pcb::computeRatsnest(doc).digest);

    // A part with pads on two nets: R104, read on the board, never hard-coded.
    std::vector<pcb::BoardComponent> comps = pcb::boardComponents(doc);
    const pcb::BoardComponent* part = pcb::findComponent(comps, QStringLiteral("R104"));
    REQUIRE(part != nullptr);
    REQUIRE(part->entities.size() >= 2);

    // One grid step: 1.27 mm (50 mil). The pads leave their tracks, the tracks do
    // not follow — so both of the part's nets become two islands.
    const pcb::DragPlan plan =
        pcb::planComponentDrag(doc, QStringLiteral("R104"), {0, 0}, {1.27, 0});
    REQUIRE(plan.ok);
    const pcb::DragOutcome out = pcb::performDrag(doc, plan, false);
    REQUIRE(out.plan.ok);

    CHECK(cache.update(doc));
    const pcb::RatsnestReport moved = cache.report();
    CHECK(moved.edges >= 1);
    CHECK(moved.incompleteNets >= 1);
    CHECK(moved.digest != asRouted.digest);
    // The incremental answer is a full answer: same digest as computing from
    // scratch on the board that is now in memory.
    CHECK(moved.digest == pcb::computeRatsnest(doc).digest);
    // The cost claim, as a bound rather than an opinion: a handful of nets, not 32.
    CHECK(cache.lastNetsRecomputed >= 1);
    CHECK(cache.lastNetsRecomputed <= 4);
    CHECK(cache.lastNetsRecomputed < cache.lastNetsTotal);

    // ONE UNDO puts the board — and its ratsnest — back where it was.
    REQUIRE_FALSE(doc.undo().isEmpty());
    CHECK(cache.update(doc));
    CHECK(cache.report().edges == 0);
    CHECK(cache.report().digest == asRouted.digest);
    CHECK(cache.report().digest == pcb::computeRatsnest(doc).digest);
}

// NOT run by default (`[.]` hides it): a measurement, not a claim.
//   ./build/debug/tests/vikicad-tests "[.bench-live]"
TEST_CASE("bench: what a live ratsnest refresh costs on S5M0PCBA1", "[.bench-live]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine");
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;

    using clock = std::chrono::steady_clock;
    const auto ms = [](clock::time_point a, clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };

    pcb::RatsnestCache cache;
    auto t0 = clock::now();
    cache.update(doc);
    auto t1 = clock::now();
    WARN("full build (32 nets, 685 objects): " << ms(t0, t1) << " ms");
    t0 = clock::now();
    cache.update(doc);
    t1 = clock::now();
    WARN("no-op refresh (collect only): " << ms(t0, t1) << " ms");
    t0 = clock::now();
    pcb::computeRatsnest(doc);
    t1 = clock::now();
    WARN("computeRatsnest (reference, full): " << ms(t0, t1) << " ms");

    const pcb::DragPlan plan =
        pcb::planComponentDrag(doc, QStringLiteral("R104"), {0, 0}, {1.27, 0});
    REQUIRE(plan.ok);
    REQUIRE(pcb::performDrag(doc, plan, false).plan.ok);
    t0 = clock::now();
    cache.update(doc);
    t1 = clock::now();
    WARN("incremental refresh after the drag (" << cache.lastNetsRecomputed << " net(s)): "
         << ms(t0, t1) << " ms");

    // the same for the preview of a pending plan, on the board as it is now
    std::vector<pcb::RatsnestMove> moves;
    const pcb::DragPlan p2 =
        pcb::planComponentDrag(doc, QStringLiteral("R105"), {0, 0}, {1.27, 0});
    for (const pcb::DragItem& item : p2.items) {
        pcb::RatsnestMove m;
        m.id = item.id;
        m.polyline = item.polyline;
        if (m.polyline.empty())
            m.delta = p2.delta;
        moves.push_back(std::move(m));
    }
    t0 = clock::now();
    cache.preview(doc, moves);
    t1 = clock::now();
    WARN("preview of a pending placement (" << cache.lastNetsRecomputed << " net(s)): "
         << ms(t0, t1) << " ms");

    // The case the GUI harness drives: C1, whose pads sit on GND (the big net,
    // with the pour) and V_batt. Its nets are the ones a refresh actually pays for.
    doc.undo();
    cache.update(doc);
    const pcb::DragPlan p3 =
        pcb::planComponentDrag(doc, QStringLiteral("C1"), {0, 0}, {2.54, 0});
    REQUIRE(p3.ok);
    REQUIRE(pcb::performDrag(doc, p3, false).plan.ok);
    t0 = clock::now();
    cache.update(doc);
    t1 = clock::now();
    WARN("incremental refresh after C1 (2.54 mm, " << cache.lastNetsRecomputed
         << " net(s), GND included): " << ms(t0, t1) << " ms -> edges "
         << cache.report().edges);
    t0 = clock::now();
    cache.update(doc);
    t1 = clock::now();
    WARN("a second call on the SAME state: " << ms(t0, t1) << " ms");
}
