#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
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
