#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/ActiveRoute.h"
#include "pcb/Drc.h"
#include "pcb/Polygon.h"
#include "pcb/Ratsnest.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

#include "PcbPourFixture.h"

// PCB-B6 (M8) — ACTIVEROUTE: a bundle of nets routed along a hand-drawn guide.
//
// Each claim is built so it can FAIL, and it is measured on the document:
//
//   * the offset polyline is a mitre, and a guide that turns too sharply for the
//     offset asked is REFUSED BY NAME — never drawn as a spike;
//   * on a toy board, three nets leave one row of pads and reach the other, each
//     on its own rule width, each lane exactly a pitch from its neighbour and no
//     copper overlapping (PCBDRC says 0, and the distances are asserted);
//   * the lane offset is SEEDED on the net's own anchor and pushed out only when
//     the pitch demands it — the `GAP` option moves the lane and the report says
//     by how much;
//   * a corridor blocked by another net is refused WHOLE in STOP (nothing
//     written, digest unchanged, the hop named with both distances), and in
//     PUSHSHOVE the same bundle is negotiated through;
//   * a net whose copper sits in three islands (two missing connections) is
//     refused by name instead of silently routing one of them; a net that is
//     already complete is SKIPPED and counted, never an error;
//   * ONE undo takes the whole bundle back — the card's own criterion;
//   * on the real S5M0PCBA1: the LED series-resistor bundle (three nets, 6 pads)
//     is taken out, routed along a guide, and compared with the Altium route the
//     board came with — same corner count, no longer, 0 DRC violations before
//     and after, every net joined. The board is skipped when it is absent.
//
// The reference board lives outside the repository: that case SKIPs when the
// file is absent, it never goes red.

using namespace viki;
using Catch::Approx;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("build")); }
    ~OpenTx() { doc.commitTransaction(); }
};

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

pcb::NetClassSet allNetsClassSet()
{
    pcb::NetClassSet set;
    pcb::NetClass all;
    all.name = QStringLiteral("All Nets");
    all.code = 0;
    all.kind = pcb::ClassKind::Net;
    all.superClass = true;
    set.classes.push_back(all);
    return set;
}

pcb::DesignRule rule(const QString& kind, int priority, const QString& param, const QString& value)
{
    pcb::DesignRule r;
    r.kind = kind;
    r.name = kind;
    r.priority = priority;
    r.scope1 = QStringLiteral("All");
    r.scope2 = QStringLiteral("All");
    r.params.push_back(pcb::makeRuleParam(param, value));
    return r;
}

pcb::RuleLibrary libraryWith(double widthMm, double gapMm)
{
    std::vector<pcb::DesignRule> rules;
    pcb::DesignRule width = rule(QStringLiteral("Width"), 1, QStringLiteral("MINLIMIT"),
                                 QStringLiteral("0.1mm"));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"), QStringLiteral("10mm")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFEREDWIDTH"),
                                              QString::number(widthMm, 'f', 4)
                                                  + QStringLiteral("mm")));
    rules.push_back(width);
    rules.push_back(rule(QStringLiteral("Clearance"), 1, QStringLiteral("GAP"),
                         QString::number(gapMm, 'f', 4) + QStringLiteral("mm")));
    pcb::RuleSet s;
    s.name = QStringLiteral("board");
    s.priority = 1;
    s.applied = true;
    s.source = QStringLiteral("test");
    s.rules.rules = std::move(rules);
    pcb::RuleLibrary lib;
    REQUIRE(lib.add(s));
    return lib;
}

// The same board rules, plus the one a layer change needs: the RoutingVias rule
// states the barrel's outer diameter and its drill. By DEFAULT nothing types a via
// size — the engine asks the rule (PCB-M8v). Issue #16 added the one spelling that
// does type one (`CHANGE … VIA <mm>`, an instance size), and the rule's own
// MINWIDTH/MAXWIDTH are what such a size is checked against, so the helper can
// state them.
pcb::RuleLibrary libraryWithVia(double widthMm, double gapMm, double viaDia, double viaHole,
                                double viaMinW = 0.0, double viaMaxW = 0.0)
{
    pcb::RuleLibrary lib = libraryWith(widthMm, gapMm);
    pcb::DesignRule via = rule(QStringLiteral("RoutingVias"), 1, QStringLiteral("WIDTH"),
                               QString::number(viaDia, 'f', 4) + QStringLiteral("mm"));
    via.params.push_back(pcb::makeRuleParam(QStringLiteral("HOLEWIDTH"),
                                            QString::number(viaHole, 'f', 4)
                                                + QStringLiteral("mm")));
    via.params.push_back(pcb::makeRuleParam(QStringLiteral("VIASTYLE"),
                                            QStringLiteral("Through Hole")));
    // The rule's own DECLARED range (issue #16): a board states MINWIDTH/MAXWIDTH,
    // and an instance size asked for by the caller is checked against them.
    if (viaMinW > 0.0)
        via.params.push_back(pcb::makeRuleParam(QStringLiteral("MINWIDTH"),
                                                QString::number(viaMinW, 'f', 4)
                                                    + QStringLiteral("mm")));
    if (viaMaxW > 0.0)
        via.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXWIDTH"),
                                                QString::number(viaMaxW, 'f', 4)
                                                    + QStringLiteral("mm")));
    // libraryWith() hands back a library holding ONE set; add the rule to it.
    for (pcb::RuleSet& s : lib.sets) {
        if (s.name == QLatin1String("board"))
            s.rules.rules.push_back(via);
    }
    return lib;
}

// Three nets leaving one row of pads at y = 10 and reaching the other at y = 0.
// Pads 0.3 mm wide on a 0.5 mm pitch: the pads keep the 0.2 mm the rules ask,
// and three 0.2 mm lanes fit between them only because the pitch is measured.
struct Toy {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Toy()
    {
        registerBuiltinCommands(processor);
        doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.2, 0.2)));
        OpenTx tx(doc);
        const double xs[3] = {-0.5, 0.0, 0.5};
        for (int i = 0; i < 3; ++i) {
            const QString net = QStringLiteral("N%1").arg(i + 1);
            addRectPad(doc, Vec2d{xs[i], 10.0}, 0.3, 1, net, QStringLiteral("J1"),
                       QString::number(i + 1));
            addRectPad(doc, Vec2d{xs[i], 0.0}, 0.3, 1, net, QStringLiteral("J2"),
                       QString::number(i + 1));
        }
    }
    CommandProcessor::Result run(const QString& line, bool strict = true)
    {
        ctx.clearMessages();
        return processor.submit(line, strict);
    }
    QString log() const
    {
        return QStringList(ctx.messages().begin(), ctx.messages().end()).join(QLatin1Char('\n'));
    }
};

std::vector<const PolylineEntity*> tracksOf(const Document& doc, const QString& net)
{
    std::vector<const PolylineEntity*> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        if (const auto* p = dynamic_cast<const PolylineEntity*>(e))
            out.push_back(p);
    }
    return out;
}

double copperLength(const Document& doc, const QString& net)
{
    double total = 0.0;
    for (const PolylineEntity* p : tracksOf(doc, net)) {
        const auto& v = p->vertices();
        for (size_t i = 0; i + 1 < v.size(); ++i)
            total += (v[i + 1].pos - v[i].pos).length();
    }
    return total;
}

pcb::ActiveRouteOptions toyBundle()
{
    pcb::ActiveRouteOptions o;
    o.nets = {QStringLiteral("N1"), QStringLiteral("N2"), QStringLiteral("N3")};
    o.guide = {Vec2d{0.0, 10.0}, Vec2d{0.0, 0.0}};
    o.layer = 1;
    o.mode = pcb::ConflictMode::Stop;
    return o;
}

// PCB-M8v — THE SAME BUNDLE, WITH A STACK: the pads are THROUGH-HOLE (layer code
// 74, so they carry copper on both layers) and the guide has three points, so one
// lane can dive between two of them and still land on copper that exists there.
// Pads 0.6 mm apart: the tracks alone would keep 0.4 mm of pitch, which the
// 0.7000 mm barrel cannot — that is what makes the barrel's pitch measurable.
struct ViaToy {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    // `viaMinW` / `viaMaxW` state the rule's own range; 0 = the rule states none.
    explicit ViaToy(double viaMinW = 0.0, double viaMaxW = 0.0, double viaHole = 0.3)
    {
        registerBuiltinCommands(processor);
        doc.setPcbDesign(
            pcb::pcbDesignToJson(allNetsClassSet(), libraryWithVia(0.2, 0.2, 0.7, viaHole, viaMinW,
                                                                  viaMaxW)));
        OpenTx tx(doc);
        const double xs[3] = {-0.6, 0.0, 0.6};
        for (int i = 0; i < 3; ++i) {
            const QString net = QStringLiteral("N%1").arg(i + 1);
            addRectPad(doc, Vec2d{xs[i], 10.0}, 0.3, 74, net, QStringLiteral("J1"),
                       QString::number(i + 1));
            addRectPad(doc, Vec2d{xs[i], 0.0}, 0.3, 74, net, QStringLiteral("J2"),
                       QString::number(i + 1));
        }
    }
    CommandProcessor::Result run(const QString& line, bool strict = true)
    {
        ctx.clearMessages();
        return processor.submit(line, strict);
    }
    QString log() const
    {
        return QStringList(ctx.messages().begin(), ctx.messages().end()).join(QLatin1Char('\n'));
    }
};

pcb::ActiveRouteOptions viaBundle()
{
    pcb::ActiveRouteOptions o;
    o.nets = {QStringLiteral("N1"), QStringLiteral("N2"), QStringLiteral("N3")};
    o.guide = {Vec2d{0.0, 10.0}, Vec2d{0.0, 6.0}, Vec2d{0.0, 0.0}};
    o.layer = 1;
    o.mode = pcb::ConflictMode::Stop;
    pcb::LaneStack stack;
    stack.net = QStringLiteral("N2");
    stack.to = 32;
    stack.changeAt = 1; // guide point 2 as typed: (0, 6)
    o.stacks.push_back(stack);
    return o;
}


// The id of a track of `net` on `layer` whose span is [x0, x1] to within the
// file's own quantum — how the real-board chain case finds the two bottom-layer
// links it is about to cut.
EntityId trackSpanning(const Document& doc, const QString& net, int layer, double x0, double x1)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        if (x.value(QStringLiteral("pcb.layer")).toInt(0) != layer)
            continue;
        const auto* p = dynamic_cast<const PolylineEntity*>(e);
        if (!p)
            continue;
        double lo = 1e9, hi = -1e9;
        for (const PolyVertex& v : p->vertices()) {
            lo = std::min(lo, v.pos.x);
            hi = std::max(hi, v.pos.x);
        }
        if (std::fabs(lo - x0) < 0.6 && std::fabs(hi - x1) < 0.6)
            return id;
    }
    return kInvalidEntityId;
}

double trackLength(const Document& doc, const QString& net, int layer)
{
    double total = 0.0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        if (x.value(QStringLiteral("pcb.layer")).toInt(0) != layer)
            continue;
        if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
            const auto& v = p->vertices();
            for (size_t i = 0; i + 1 < v.size(); ++i)
                total += (v[i + 1].pos - v[i].pos).length();
        }
    }
    return total;
}

} // namespace

// ---------------------------------------------------------------- geometry

TEST_CASE("ACTIVEROUTE geometry: the lane is a mitre, and a sharp turn is refused",
          "[pcb][activeroute]")
{
    std::vector<Vec2d> out;
    QString why;

    // A straight guide: the offset is the perpendicular, full length.
    REQUIRE(pcb::offsetGuide({Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}}, 1.5, out, why));
    REQUIRE(out.size() == 2);
    CHECK(out[0].x == Approx(0.0));
    CHECK(out[0].y == Approx(1.5));
    CHECK(out[1].x == Approx(10.0));
    CHECK(out[1].y == Approx(1.5));

    // A right angle: the mitre lands on the corner of the offset square, i.e. the
    // same distance from both legs — that is what keeps a lane equidistant.
    REQUIRE(pcb::offsetGuide({Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}}, 1.0, out,
                             why));
    REQUIRE(out.size() == 3);
    CHECK(out[1].x == Approx(9.0));
    CHECK(out[1].y == Approx(1.0));

    // The same corner taken from the other side: symmetric.
    REQUIRE(pcb::offsetGuide({Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}}, -1.0, out,
                             why));
    CHECK(out[1].x == Approx(11.0));
    CHECK(out[1].y == Approx(-1.0));

    // A guide that doubles back cannot be offset, and the refusal names the vertex.
    CHECK_FALSE(pcb::offsetGuide({Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, Vec2d{0.0, 0.0}}, 1.0, out,
                                why));
    CHECK(why.contains(QStringLiteral("reverses")));
    CHECK(why.contains(QStringLiteral("point 2")));

    // A very sharp turn is refused rather than drawn as a 5x spike.
    CHECK_FALSE(pcb::offsetGuide(
        {Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, Vec2d{0.5, 0.5}}, 1.0, out, why));
    CHECK(why.contains(QStringLiteral("too sharp")));
    CHECK(why.contains(QStringLiteral("point 2")));
}

// ------------------------------------------------------------- the toy board

TEST_CASE("ACTIVEROUTE routes a bundle of three nets, each on its rule width, no overlap",
          "[pcb][activeroute]")
{
    Toy toy;
    const QString before = queryjson::documentDigest(toy.doc);

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);
    REQUIRE(pcb::runDrc(toy.doc, classes, lib, matrix).totalViolations() == 0);

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, toyBundle(), classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.netsRouted == 3);
    CHECK(rep.netsRefused == 0);
    CHECK(rep.segments == 3); // one straight lane per net: the guide is straight
    CHECK(rep.corners == 0);  // and the tails are zero-length here

    // EVERY net is on its own width, asked for from the rules, not from a habit.
    for (int i = 1; i <= 3; ++i) {
        const QString net = QStringLiteral("N%1").arg(i);
        const std::vector<const PolylineEntity*> tracks = tracksOf(toy.doc, net);
        REQUIRE(tracks.size() == 1);
        CHECK(tracks.front()->width() == Approx(0.2));
        // and the lane sits on the net's own x: seeded on its anchor.
        CHECK(tracks.front()->vertices().front().pos.x == Approx(-0.5 + 0.5 * (i - 1)));
        CHECK(copperLength(toy.doc, net) == Approx(10.0).margin(1e-6));
    }
    // NO OVERLAP: the DRC measures every pair of copper objects of different nets.
    const pcb::DrcReport drc = pcb::runDrc(toy.doc, classes, lib, matrix);
    CHECK(drc.totalViolations() == 0);
    CHECK(drc.minClearance >= 0.2 - 1e-9); // 0.3 mm between two 0.2 mm lanes

    // The ratsnest is the proof the copper JOINS the pads, not just that it exists.
    for (int i = 1; i <= 3; ++i) {
        const pcb::RatsnestReport rn =
            pcb::computeRatsnest(toy.doc, QStringLiteral("N%1").arg(i));
        REQUIRE(rn.netsDetail.size() == 1);
        CHECK(rn.netsDetail.front().edges == 0);
    }

    // The bundle is ONE undo: the document digest comes back exactly.
    CHECK(toy.doc.undoDepth() == 2); // the build, then the bundle
    CHECK(toy.doc.undo() == QLatin1String("ACTIVEROUTE"));
    CHECK(queryjson::documentDigest(toy.doc) == before);
}

TEST_CASE("ACTIVEROUTE: the offset is seeded on the anchor and GAP pushes the lane out",
          "[pcb][activeroute]")
{
    Toy toy;
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);

    pcb::ActiveRouteOptions o = toyBundle();
    // The corridor starts and ends BETWEEN the pad rows, so the fan-in and the
    // fan-out are diagonal tails and the lanes are not squeezed by the pads.
    o.guide = {Vec2d{0.0, 8.0}, Vec2d{0.0, 2.0}};
    o.extraGap = 0.3; // the rules ask 0.2; a bundle that keeps 0.5 between lanes
    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, o, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    REQUIRE(rep.ok);
    REQUIRE(rep.laneDetail.size() == 3);

    // Pitch = 0.2/2 + 0.2 + 0.3 + 0.2/2 = 0.7 mm. Lane 0 keeps its own anchor
    // (-0.5); lane 1 would be at 0.0, so it is pushed to -0.5 + 0.7 = 0.2; lane 2
    // follows at 0.9. The pads are NOT moved, so the fan-in absorbs the shift.
    CHECK(rep.laneDetail[0].offset == Approx(-0.5).margin(1e-9));
    CHECK(rep.laneDetail[1].offset == Approx(0.2).margin(1e-9));
    CHECK(rep.laneDetail[2].offset == Approx(0.9).margin(1e-9));
    CHECK(rep.laneDetail[1].gap == Approx(0.2));
    CHECK(rep.bundleWidth == Approx(0.9 + 0.1 - (-0.5 - 0.1)));
    // The fan-in tail is a real corner now (the lane is no longer under its pad).
    CHECK(rep.laneDetail[1].corners == 2);
    CHECK(rep.laneDetail[0].corners == 0); // lane 0 did not move: still straight

    const pcb::DrcReport drc = pcb::runDrc(toy.doc, classes, lib, matrix);
    CHECK(drc.totalViolations() == 0);
}

TEST_CASE("ACTIVEROUTE refuses a corridor blocked by another net, whole, in STOP",
          "[pcb][activeroute]")
{
    Toy toy;
    {
        OpenTx tx(toy.doc);
        // A wall of another net ACROSS the corridor, at y = 5. A crossing obstacle
        // is exactly what push-and-shove cannot displace (pcb/Route.h says so), so
        // this is the honest "the bundle cannot be laid" case.
        addTrack(toy.doc, Vec2d{-3.0, 5.0}, Vec2d{3.0, 5.0}, 0.2, 1, QStringLiteral("WALL"));
    }
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);
    const QString before = queryjson::documentDigest(toy.doc);

    // STOP: measured, refused, NOTHING written.
    pcb::ActiveRouteOptions stopMode = toyBundle();
    stopMode.mode = pcb::ConflictMode::Stop;
    pcb::ActiveRouteReport refused;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        refused = pcb::activeRoute(toy.doc, stopMode, classes, lib, matrix);
        if (refused.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(refused, QStringLiteral("toy")).toStdString());
    CHECK_FALSE(refused.ok);
    CHECK(refused.written == false);
    CHECK(refused.refusedHops == 3); // one hop per lane hits the wall
    CHECK(refused.error.contains(QStringLiteral("not clean")));
    CHECK(refused.error.contains(QStringLiteral("STOP")));
    CHECK(refused.error.contains(QStringLiteral("required by the rules")));
    CHECK(queryjson::documentDigest(toy.doc) == before); // byte for byte
    CHECK(toy.doc.undoDepth() == 2);                     // no journal step either

    // A negotiating mode gets as far as it can, and the CROSSING wall is refused
    // by name there too: the write pass fails, the caller rolls back, and the
    // board still holds nothing of the bundle.
    pcb::ActiveRouteOptions push = toyBundle();
    push.mode = pcb::ConflictMode::PushShove;
    pcb::ActiveRouteReport negotiated;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        negotiated = pcb::activeRoute(toy.doc, push, classes, lib, matrix);
        if (negotiated.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(negotiated, QStringLiteral("toy")).toStdString());
    CHECK(negotiated.refusedHops == 3);     // the dry run SAW the wall
    CHECK_FALSE(negotiated.ok);             // and the negotiation could not clear it
    CHECK(negotiated.writeRefusals > 0);
    CHECK(queryjson::documentDigest(toy.doc) == before); // the rollback took it all back
}

TEST_CASE("ACTIVEROUTE hands the conflict mode down to the router: IGNORE writes what STOP refuses",
          "[pcb][activeroute]")
{
    Toy toy;
    {
        OpenTx tx(toy.doc);
        // The same crossing wall as above: STOP cannot lay anything through it, and
        // IGNORE is the mode that writes anyway and leaves the violation to the DRC.
        // This is what proves the mode REACHES pcb/Route.cpp (C1) instead of being
        // read and dropped on the floor.
        addTrack(toy.doc, Vec2d{-3.0, 5.0}, Vec2d{3.0, 5.0}, 0.2, 1, QStringLiteral("WALL"));
    }
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);

    pcb::ActiveRouteOptions o = toyBundle();
    o.mode = pcb::ConflictMode::Ignore;
    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, o, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.netsRouted == 3);
    CHECK(rep.refusedHops == 3);  // the dry run still SAW the wall and said so
    CHECK(rep.writeRefusals == 0); // and IGNORE wrote through it anyway
    const pcb::DrcReport drc = pcb::runDrc(toy.doc, classes, lib, matrix);
    CHECK(drc.totalViolations() >= 3); // one crossing per lane, named by the DRC
}

TEST_CASE("ACTIVEROUTE routes a net in three islands as a chain of two lanes",
          "[pcb][activeroute]")
{
    Toy toy;
    {
        OpenTx tx(toy.doc);
        // N1 gains a third island: three pads in a column, none joined, so the net
        // misses TWO connections — the case this module used to refuse outright.
        addRectPad(toy.doc, Vec2d{-0.5, 5.0}, 0.3, 1, QStringLiteral("N1"), QStringLiteral("J3"),
                   QStringLiteral("1"));
        // N3 is already routed: one track joins its two pads.
        addTrack(toy.doc, Vec2d{0.5, 0.0}, Vec2d{0.5, 10.0}, 0.2, 1, QStringLiteral("N3"));
    }
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);
    const QString before = queryjson::documentDigest(toy.doc);

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, toyBundle(), classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    REQUIRE(rep.ok);
    // N1 takes TWO lanes and N2 one; N3 is skipped as already complete.
    CHECK(rep.netsRouted == 2);
    CHECK(rep.netsSkipped == 1);
    CHECK(rep.netsRefused == 0);
    CHECK(rep.connections == 3);
    CHECK(rep.connectionsRouted == 3);
    REQUIRE(rep.laneDetail.size() == 3);

    // The two lanes of N1 are the SAME net and the same copper: same offset, no
    // pitch between them, and they meet on the middle pad.
    const pcb::ActiveRouteNet& a = rep.laneDetail[0];
    const pcb::ActiveRouteNet& b = rep.laneDetail[1];
    CHECK(a.name == QLatin1String("N1"));
    CHECK(b.name == QLatin1String("N1"));
    CHECK(a.connection == 1);
    CHECK(a.connections == 2);
    CHECK(b.connection == 2);
    CHECK(b.connections == 2);
    CHECK(a.offset == Approx(b.offset).margin(1e-9));
    CHECK(a.islands == 3);
    CHECK(a.connected);
    CHECK(b.connected);
    CHECK(a.length == Approx(5.0).margin(1e-6)); // pad y=10 -> y=5
    CHECK(b.length == Approx(5.0).margin(1e-6)); // pad y=5  -> y=0

    // The ratsnest is the proof the CHAIN joins: N1 has no edge left.
    const pcb::RatsnestReport rn1 = pcb::computeRatsnest(toy.doc, QStringLiteral("N1"));
    REQUIRE(rn1.netsDetail.size() == 1);
    CHECK(rn1.netsDetail.front().edges == 0);
    CHECK(rn1.netsDetail.front().groups == 1);

    const pcb::DrcReport drc = pcb::runDrc(toy.doc, classes, lib, matrix);
    CHECK(drc.totalViolations() == 0);

    // One undo takes the whole chain back.
    CHECK(toy.doc.undo() == QLatin1String("ACTIVEROUTE"));
    CHECK(queryjson::documentDigest(toy.doc) == before);
}

TEST_CASE("ACTIVEROUTE routes a six-pad net as a chain of five lanes", "[pcb][activeroute]")
{
    Toy toy;
    {
        OpenTx tx(toy.doc);
        // N1 becomes a column of six pads (y = 10, 8, 6, 4, 2, 0): six islands,
        // five connections — the 6-pad case the card asks to be routable.
        for (int y = 8; y >= 2; y -= 2)
            addRectPad(toy.doc, Vec2d{-0.5, double(y)}, 0.3, 1, QStringLiteral("N1"),
                       QStringLiteral("J3"), QString::number(y));
    }
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);

    const pcb::RatsnestReport before = pcb::computeRatsnest(toy.doc, QStringLiteral("N1"));
    REQUIRE(before.netsDetail.size() == 1);
    REQUIRE(before.netsDetail.front().groups == 6);
    REQUIRE(before.netsDetail.front().edges == 5);

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, toyBundle(), classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    REQUIRE(rep.ok);
    REQUIRE(rep.connections == 7); // N1's five, N2's one, N3's one
    CHECK(rep.connectionsRouted == 7);
    CHECK(rep.netsRouted == 3);
    CHECK(rep.netsRefused == 0);

    // Five lanes carry N1, numbered 1/5 .. 5/5, each the 2 mm between two pads.
    int n1 = 0;
    for (const pcb::ActiveRouteNet& lane : rep.laneDetail) {
        if (lane.name != QLatin1String("N1"))
            continue;
        ++n1;
        CHECK(lane.connections == 5);
        CHECK(lane.connection == n1);
        CHECK(lane.connected);
        CHECK(lane.length == Approx(2.0).margin(1e-6));
    }
    CHECK(n1 == 5);

    const pcb::RatsnestReport after = pcb::computeRatsnest(toy.doc, QStringLiteral("N1"));
    REQUIRE(after.netsDetail.size() == 1);
    CHECK(after.netsDetail.front().edges == 0);
    CHECK(after.netsDetail.front().groups == 1);
    CHECK(pcb::runDrc(toy.doc, classes, lib, matrix).totalViolations() == 0);
}

// ------------------------------------------------------------ the stack (M8v)

TEST_CASE("ACTIVEROUTE dives at a guide point: one via, both layers, one undo",
          "[pcb][activeroute]")
{
    ViaToy toy;
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);
    REQUIRE(pcb::runDrc(toy.doc, classes, lib, matrix).totalViolations() == 0);

    const QString before = queryjson::documentDigest(toy.doc);
    const int undoBefore = toy.doc.undoDepth();

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, viaBundle(), classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.netsRouted == 3);
    CHECK(rep.connectionsRouted == 3);

    // ONE barrel, measured before it was written, and placed.
    CHECK(rep.measuredVias == 1);
    CHECK(rep.refusedVias == 0);
    CHECK(rep.vias == 1);
    REQUIRE(rep.viasCreated.size() == 1);

    // The lane that asked for the change is the one that got it — and the others
    // did not. The size is the board's, not a constant.
    REQUIRE(rep.laneDetail.size() == 3);
    const pcb::ActiveRouteNet& n2 = rep.laneDetail.at(1);
    CHECK(n2.name == QLatin1String("N2"));
    CHECK(n2.changeLayer == 32);
    CHECK(n2.changeAt == 2);                       // guide point 2, counted from 1
    CHECK(n2.layer == 1);
    CHECK(n2.vias == 1);
    CHECK(n2.viaDiameter == Approx(0.7).margin(1e-9));
    CHECK(n2.viaHole == Approx(0.3).margin(1e-9));
    CHECK(n2.viaRule == QLatin1String("RoutingVias"));
    CHECK(n2.connected);
    CHECK(n2.edgesAfter == 0);
    CHECK(rep.laneDetail.at(0).changeLayer == 0);
    CHECK(rep.laneDetail.at(2).changeLayer == 0);
    // A lane carrying a barrel is NOT glossed, and the report says so.
    CHECK(rep.glossSkipped == 1);
    CHECK(rep.glossRan);

    // THE COPPER IS ON BOTH LAYERS: the second half of N2 is on layer 32, and the
    // other two lanes never leave layer 1.
    CHECK(trackLength(toy.doc, QStringLiteral("N2"), 1) > 3.0);
    CHECK(trackLength(toy.doc, QStringLiteral("N2"), 32) > 3.0);
    CHECK(trackLength(toy.doc, QStringLiteral("N1"), 32) == 0.0);
    CHECK(trackLength(toy.doc, QStringLiteral("N3"), 32) == 0.0);

    // The barrel is a circle of the rule's diameter, at the change point, joining
    // the two layers — and it sits on a node of the lane's own polyline.
    const Entity* via = toy.doc.entity(rep.viasCreated.front());
    REQUIRE(via);
    CHECK(via->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("via"));
    CHECK(via->extra().value(QStringLiteral("pcb.via_layers")).toString() == QLatin1String("1-32"));
    CHECK(via->extra().value(QStringLiteral("pcb.net")).toString() == QLatin1String("N2"));
    const auto* circle = dynamic_cast<const CircleEntity*>(via);
    REQUIRE(circle);
    CHECK(circle->radius() == Approx(0.35).margin(1e-9));
    CHECK(circle->center().x == Approx(n2.viaAt.x).margin(1e-9));
    CHECK(circle->center().y == Approx(n2.viaAt.y).margin(1e-9));
    CHECK(circle->center().y == Approx(6.0).margin(1e-6)); // the middle guide point

    // ... AND THE DRC SEES THE BARREL ON BOTH LAYERS (the M8v fix): a via it cannot
    // see on layer 32 would make the bottom half of this lane unprovable.
    const pcb::DrcReport drc = pcb::runDrc(toy.doc, classes, lib, matrix);
    CHECK(drc.viaLayers == 1);
    CHECK(drc.totalViolations() == 0);

    // ONE undo takes the tracks AND the barrel back.
    CHECK(toy.doc.undoDepth() == undoBefore + 1);
    toy.doc.undo();
    CHECK(queryjson::documentDigest(toy.doc) == before);
}

TEST_CASE("ACTIVEROUTE names a lane's via size: the barrel is that size, measured, one undo",
          "[pcb][activeroute][via-size]")
{
    // ISSUE #16 — the board S5M0PCBA1 carries 113 barrels in three sizes while its
    // RoutingVias rule states one, so "reproduce the board" needs an instance size.
    // This is that size, on the same toy the rule-sized dive uses: the barrel must
    // come out EXACTLY as asked (not the rule's 0.7000), the drill stays the rule's
    // (the model carries no per-via hole), the size is what the PITCH is computed
    // from, and the report says the number was asked for.
    ViaToy toy;
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);
    REQUIRE(pcb::runDrc(toy.doc, classes, lib, matrix).totalViolations() == 0);

    const QString before = queryjson::documentDigest(toy.doc);
    const int undoBefore = toy.doc.undoDepth();

    pcb::ActiveRouteOptions o = viaBundle();
    REQUIRE(o.stacks.size() == 1);
    o.stacks.front().viaDiameter = 0.4064; // one of the board's own three sizes

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, o, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.vias == 1);
    CHECK(rep.measuredVias == 1);

    REQUIRE(rep.laneDetail.size() == 3);
    const pcb::ActiveRouteNet& n2 = rep.laneDetail.at(1);
    CHECK(n2.name == QLatin1String("N2"));
    CHECK(n2.viaDiameter == Approx(0.4064).margin(1e-9)); // ASKED FOR, not 0.7000
    CHECK(n2.viaHole == Approx(0.3).margin(1e-9));        // the rule's drill
    CHECK(n2.viaRule == QLatin1String("RoutingVias"));    // the rule still answered
    CHECK(n2.viaSizeSource == QLatin1String("CHANGE VIA"));
    CHECK(n2.connected);
    CHECK(n2.edgesAfter == 0);

    // The copper object is a circle of the ASKED radius, at the change point.
    const Entity* via = toy.doc.entity(rep.viasCreated.front());
    REQUIRE(via);
    const auto* circle = dynamic_cast<const CircleEntity*>(via);
    REQUIRE(circle);
    CHECK(circle->radius() == Approx(0.2032).margin(1e-9));
    CHECK(circle->center().y == Approx(6.0).margin(1e-6));

    // THE SIZE ENTERED THE PITCH, not only the drawing: 0.4064/2 + 0.2 (clearance)
    // + 0.1 (half a 0.2 mm track) = 0.5032 mm, against the 0.6500 a 0.7000 barrel
    // forces on the same bundle — the number the report prints, not an impression.
    const QString text = pcb::activeRouteToText(rep, QStringLiteral("toy"));
    CHECK(text.contains(QStringLiteral("0.5032 mm apart at guide point 2 (0.4064 mm via "
                                       "diameter")));

    // The DRC measures the barrel on both layers, and the board stays clean.
    CHECK(pcb::runDrc(toy.doc, classes, lib, matrix).viaLayers == 1);
    CHECK(pcb::runDrc(toy.doc, classes, lib, matrix).totalViolations() == 0);

    // The report distinguishes an asked-for size from a rule-resolved one.
    CHECK(text.contains(QStringLiteral("via 0.4064 mm (drill 0.3000 mm) from RoutingVias at "
                                       "guide point 2")));
    CHECK(text.contains(QStringLiteral("via size asked for, checked against the rule")));

    // ONE undo takes the tracks AND the barrel back, exactly.
    CHECK(toy.doc.undoDepth() == undoBefore + 1);
    toy.doc.undo();
    CHECK(queryjson::documentDigest(toy.doc) == before);
}

TEST_CASE("ACTIVEROUTE refuses a named via size the board's own rule forbids, writing nothing",
          "[pcb][activeroute][via-size]")
{
    // ISSUE #16 — a number typed is not a licence. The rule states the range the
    // board accepts (MINWIDTH 0.3 / MAXWIDTH 0.7 here, as on S5M0PCBA1 where they
    // are 0.3 and 7.0), and the barrel must also surround the rule's drill. Each
    // refusal is BY NAME, with the rule, the parameter and its value, and NOTHING
    // is written — the digest does not move and the journal does not grow.
    ViaToy toy(0.3, 0.7);
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);

    const QString before = queryjson::documentDigest(toy.doc);
    const int undoBefore = toy.doc.undoDepth();

    // (a) ABOVE the rule's MAXWIDTH.
    pcb::ActiveRouteOptions tooBig = viaBundle();
    tooBig.stacks.front().viaDiameter = 0.9;
    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, tooBig, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(rep.error.toStdString());
    CHECK_FALSE(rep.ok);
    CHECK(rep.vias == 0);
    CHECK(rep.error.contains(QStringLiteral("0.9000 mm via")));
    CHECK(rep.error.contains(QStringLiteral("above the RoutingVias rule's MAXWIDTH (0.7000 mm)")));
    CHECK(queryjson::documentDigest(toy.doc) == before);
    CHECK(toy.doc.undoDepth() == undoBefore);

    // (b) NOT LARGER THAN THE RULE'S DRILL: a barrel with no wall is not a barrel.
    pcb::ActiveRouteOptions noWall = viaBundle();
    noWall.stacks.front().viaDiameter = 0.25;
    rep = pcb::ActiveRouteReport();
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, noWall, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(rep.error.toStdString());
    CHECK_FALSE(rep.ok);
    CHECK(rep.error.contains(QStringLiteral("does not exceed the RoutingVias rule's HOLEWIDTH "
                                            "(0.3000 mm)")));
    CHECK(queryjson::documentDigest(toy.doc) == before);
    CHECK(toy.doc.undoDepth() == undoBefore);

    // (c) BELOW the rule's MINWIDTH while still wider than the drill: with a 0.2 mm
    //     drill the wall check passes at 0.30 mm, so the RANGE is what refuses it —
    //     the bound is exercised on its own, not hidden behind the drill one.
    ViaToy narrow(0.35, 0.7, 0.2);
    pcb::NetClassSet classes2;
    pcb::RuleLibrary lib2;
    pcb::ClearanceMatrix matrix2;
    pcb::pcbDesignFromJson(narrow.doc.pcbDesign(), classes2, lib2, matrix2);
    const QString before2 = queryjson::documentDigest(narrow.doc);

    pcb::ActiveRouteOptions tooSmall = viaBundle();
    tooSmall.stacks.front().viaDiameter = 0.30; // > 0.2 hole, < 0.35 MINWIDTH
    pcb::ActiveRouteReport small;
    {
        TransactionScope tx(narrow.doc, QStringLiteral("ACTIVEROUTE"));
        small = pcb::activeRoute(narrow.doc, tooSmall, classes2, lib2, matrix2);
        if (small.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(small.error.toStdString());
    CHECK_FALSE(small.ok);
    CHECK(small.error.contains(QStringLiteral("below the RoutingVias rule's MINWIDTH (0.3500 mm)")));
    CHECK(queryjson::documentDigest(narrow.doc) == before2);

    // (d) THE CONTROL: the same board, a size INSIDE the range, is accepted — which
    //     is what proves the refusals above are about the bounds and not about
    //     "any instance size is refused".
    pcb::ActiveRouteOptions inside = viaBundle();
    inside.stacks.front().viaDiameter = 0.40;
    pcb::ActiveRouteReport good;
    {
        TransactionScope tx(narrow.doc, QStringLiteral("ACTIVEROUTE"));
        good = pcb::activeRoute(narrow.doc, inside, classes2, lib2, matrix2);
        if (good.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(good.error.toStdString());
    CHECK(good.ok);
    CHECK(good.laneDetail.at(1).viaDiameter == Approx(0.40).margin(1e-9));
    CHECK(good.laneDetail.at(1).viaSizeSource == QLatin1String("CHANGE VIA"));
}

TEST_CASE("ACTIVEROUTE accepts VIA <mm> in the grammar, and refuses a word that is not a size",
          "[pcb][activeroute][via-size][grammar]")
{
    ViaToy toy;
    // The spelling of issue #16, typed exactly as documented.
    toy.run(QStringLiteral("ACTIVEROUTE NET N1 NET N2 NET N3 GUIDE 0,10 0,6 0,0 LAYER 1 "
                           "CHANGE N2 32 VIA 0.4064 AT 2"));
    CHECK(toy.log().contains(QStringLiteral("via 0.4064 mm")));
    CHECK(toy.log().contains(QStringLiteral("via size asked for")));
    CHECK(toy.log().contains(QStringLiteral("· connected")));

    // A word where a diameter belongs is named, and the gesture stops before any
    // guide is laid (nothing to undo: no transaction was ever opened).
    ViaToy fresh;
    fresh.run(QStringLiteral("ACTIVEROUTE NET N1 NET N2 NET N3 GUIDE 0,10 0,6 0,0 LAYER 1 "
                             "CHANGE N2 32 VIA abc AT 2"),
              /*strict=*/false);
    CHECK(fresh.log().contains(
        QStringLiteral("'abc' is not a via diameter (a positive number of mm)")));

    // A clause cut short is named, not silently dropped: `CHANGE N2 32 VIA` has no
    // AT and no point, so the grammar asks for the whole clause (with the optional
    // VIA in it, so the caller sees the spelling).
    ViaToy empty;
    empty.run(QStringLiteral("ACTIVEROUTE NET N1 NET N2 NET N3 GUIDE 0,10 0,6 0,0 "
                             "CHANGE N2 32 VIA"),
              /*strict=*/false);
    CHECK(empty.log().contains(QStringLiteral("give CHANGE <net|*> <layer> [VIA <mm>] AT "
                                              "<guide point>")));
}

TEST_CASE("ACTIVEROUTE spaces the bundle by the BARREL where it dives, not by the track",
          "[pcb][activeroute]")
{
    ViaToy toy;
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);

    // (a) The same three lanes, NO stack: seeded on their own pads, 0.6 mm apart,
    //     because the tracks' own pitch is only 0.4000 mm.
    pcb::ActiveRouteOptions flat = viaBundle();
    flat.stacks.clear();
    flat.guide = {Vec2d{0.0, 10.0}, Vec2d{0.0, 0.0}};
    pcb::ActiveRouteReport plain;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        plain = pcb::activeRoute(toy.doc, flat, classes, lib, matrix);
        tx.rollback(); // measured, then taken back: the board stays as it was
    }
    REQUIRE(plain.ok);
    REQUIRE(plain.laneDetail.size() == 3);
    const double plainStep1 = plain.laneDetail.at(1).offset - plain.laneDetail.at(0).offset;
    const double plainStep2 = plain.laneDetail.at(2).offset - plain.laneDetail.at(1).offset;
    CHECK(plainStep1 == Approx(0.6).margin(1e-6));
    CHECK(plainStep2 == Approx(0.6).margin(1e-6));

    // (b) With the dive, the same pair of lanes MUST keep 0.7000/2 + 0.2000 +
    //     0.2000/2 = 0.6500 mm — the barrel's radius, not the track's.
    pcb::ActiveRouteReport dived;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        dived = pcb::activeRoute(toy.doc, viaBundle(), classes, lib, matrix);
        tx.rollback();
    }
    REQUIRE(dived.ok);
    const double divedStep1 = dived.laneDetail.at(1).offset - dived.laneDetail.at(0).offset;
    const double divedStep2 = dived.laneDetail.at(2).offset - dived.laneDetail.at(1).offset;
    CHECK(divedStep1 == Approx(0.65).margin(1e-6));
    CHECK(divedStep2 == Approx(0.65).margin(1e-6));
    CHECK(divedStep1 > plainStep1); // the barrel is what widened the bundle
    CHECK(pcb::activeRouteToText(dived, QStringLiteral("toy"))
              .contains(QStringLiteral("the pitch is the BARREL's")));
}

TEST_CASE("ACTIVEROUTE refuses the barrel by name when it does not fit, writing nothing",
          "[pcb][activeroute]")
{
    ViaToy toy;
    {
        OpenTx tx(toy.doc);
        // A wall of ANOTHER net on the BOTTOM layer, close to where N2 would put
        // its barrel but clear of the 0.2000 mm track that runs down there: the
        // barrel (0.3500 mm of radius) does not fit, the track does.
        addTrack(toy.doc, Vec2d{0.6, 6.0}, Vec2d{2.5, 6.0}, 0.2, 32, QStringLiteral("WALL"));
    }
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(toy.doc.pcbDesign(), classes, lib, matrix);

    const QString before = queryjson::documentDigest(toy.doc);
    const int undoBefore = toy.doc.undoDepth();

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(toy.doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(toy.doc, viaBundle(), classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy")).toStdString());
    CHECK_FALSE(rep.ok);
    CHECK_FALSE(rep.written);
    CHECK(rep.measuredVias == 1);
    CHECK(rep.refusedVias == 1);
    CHECK(rep.vias == 0);
    CHECK(rep.created.empty());
    CHECK(rep.viasCreated.empty());
    // The refusal NAMES the lane, the guide point, the obstacle and both distances.
    CHECK(rep.error.contains(QStringLiteral("the via of the lane does not fit at guide point 2")));
    CHECK(rep.error.contains(QStringLiteral("WALL")));
    CHECK(rep.error.contains(QStringLiteral("required by the rules")));
    CHECK(rep.error.contains(QStringLiteral("STOP")));
    // Nothing was written and nothing was journaled.
    CHECK(queryjson::documentDigest(toy.doc) == before);
    CHECK(toy.doc.undoDepth() == undoBefore);
}
TEST_CASE("ACTIVEROUTE is a command: ONE transaction, one line per lane, one UNDO",
          "[pcb][activeroute]")
{
    Toy toy;
    const QString before = queryjson::documentDigest(toy.doc);
    const CommandProcessor::Result r =
        toy.run(QStringLiteral("ACTIVEROUTE NET N1 NET N2 NET N3 GUIDE 0,10 0,0 LAYER 1 MODE STOP"));
    const QString log = toy.log();
    INFO(log.toStdString());
    CHECK(r.ok);
    CHECK(log.contains(QStringLiteral("nets        3 requested · 3 routed")));
    CHECK(log.contains(QStringLiteral("lane 0  N1")));
    CHECK(log.contains(QStringLiteral("width 0.2000 mm from PREFEREDWIDTH of Width")));
    CHECK(log.contains(QStringLiteral("connected")));
    CHECK(log.contains(QStringLiteral("one transaction 'ACTIVEROUTE'")));
    CHECK(toy.doc.undoDepth() == 2);

    // The command refuses an incomplete request instead of guessing. One NET is a
    // legal request now (a net can need several lanes), but a bundle is still at
    // least two LANES — a single complete net has nothing to lay.
    toy.run(QStringLiteral("ACTIVEROUTE NET N1 GUIDE 0,10 0,0"));
    CHECK(toy.log().contains(QStringLiteral("fewer than two connections")));

    toy.run(QStringLiteral("ACTIVEROUTE GUIDE 0,10 0,0"));
    CHECK(toy.log().contains(QStringLiteral("at least one net")));

    // PCB-M8g: a line with no GUIDE no longer refuses — it opens the GESTURE (the
    // guide is what the mouse draws). Under `strict` (headless, one implicit
    // Finish) the gesture is still an ERROR, because nothing was laid: an
    // incomplete request is refused, never guessed.
    const CommandProcessor::Result open =
        toy.run(QStringLiteral("ACTIVEROUTE NET N1 NET N2"), /*strict=*/true);
    CHECK_FALSE(open.ok);
    CHECK(toy.log().contains(QStringLiteral("GUIDE needs at least two points")));
    CHECK_FALSE(toy.processor.hasActiveCommand());

    CHECK(toy.doc.undo() == QLatin1String("ACTIVEROUTE"));
    CHECK(queryjson::documentDigest(toy.doc) == before);
}

// ---------------------------------------------- PCB-M8g: ACTIVEROUTE by mouse
//
// The command is reachable from the WINDOW (a keymap row builds the Route menu,
// the menu runs the same public path a typed line takes) and it collects its
// guide from the mouse. What is asserted here is exactly what a canvas click
// hands over, one InputValue at a time — the canvas does nothing but deliver
// these (CanvasWidget::handleLeftClick -> provideInput(makePoint …)).

namespace {

std::vector<EntityId> idsWithNet(const Document& doc, const QString& net)
{
    std::vector<EntityId> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.net")).toString() == net)
            out.push_back(id);
    }
    return out;
}

void selectNets(Toy& toy)
{
    for (int i = 1; i <= 3; ++i)
        for (const EntityId id : idsWithNet(toy.doc, QStringLiteral("N%1").arg(i)))
            toy.selection.add(id);
}

} // namespace

TEST_CASE("ACTIVEROUTE takes points: the selection names the nets, the clicks lay the guide",
          "[pcb][activeroute]")
{
    Toy toy;
    selectNets(toy);
    REQUIRE(toy.selection.size() == 6);
    const QString before = queryjson::documentDigest(toy.doc);
    const int undoBefore = toy.doc.undoDepth();

    toy.ctx.clearMessages();
    CHECK(toy.processor.submit(QStringLiteral("ACTIVEROUTE"), /*strict=*/false).pending);
    // The first click on the canvas answers the OPTIONS prompt with "take the
    // defaults" — the canvas' own contract for a Text stage (handleLeftClick).
    toy.processor.provideInput(InputValue::makeText(QString()));
    const QString opened = toy.log();
    INFO(opened.toStdString());
    CHECK(opened.contains(QStringLiteral("3 net(s) from the selection — N1, N2, N3")));
    CHECK(toy.processor.currentRequest().kind == InputKind::Point);

    toy.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 10.0}));
    CHECK(toy.log().contains(QStringLiteral("guide point 1 at (0.0000, 10.0000)")));
    toy.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    CHECK(toy.log().contains(QStringLiteral("2 point(s) collected")));

    // Enter: the guide is validated and the bundle is laid in ONE transaction.
    toy.processor.provideInput(InputValue::makeFinish());
    const QString log = toy.log();
    INFO(log.toStdString());
    CHECK_FALSE(toy.processor.hasActiveCommand());
    CHECK(log.contains(QStringLiteral("2 guide point(s) collected from the mouse")));
    CHECK(log.contains(QStringLiteral("nets        3 requested · 3 routed")));
    CHECK(log.contains(QStringLiteral("connected")));
    CHECK(log.contains(QStringLiteral("one transaction 'ACTIVEROUTE'")));
    CHECK(toy.doc.undoDepth() == undoBefore + 1);
    CHECK(toy.doc.undo() == QLatin1String("ACTIVEROUTE"));
    CHECK(queryjson::documentDigest(toy.doc) == before);
}

TEST_CASE("ACTIVEROUTE: Escape during the guide abandons it and writes nothing",
          "[pcb][activeroute]")
{
    Toy toy;
    selectNets(toy);
    const QString before = queryjson::documentDigest(toy.doc);
    const int undoBefore = toy.doc.undoDepth();

    toy.ctx.clearMessages();
    toy.processor.submit(QStringLiteral("ACTIVEROUTE"), /*strict=*/false);
    toy.processor.provideInput(InputValue::makeText(QString()));
    toy.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 10.0}));
    toy.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 5.0}));
    toy.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    CHECK(toy.log().contains(QStringLiteral("3 point(s) collected")));

    // This is what CanvasWidget::keyPressEvent does on Escape: cancelActive(),
    // which calls Command::onCancel — the guide must not outlive its command.
    toy.processor.cancelActive();
    const QString log = toy.log();
    INFO(log.toStdString());
    CHECK_FALSE(toy.processor.hasActiveCommand());
    CHECK(log.contains(QStringLiteral("the guide (3 point(s)) was abandoned")));
    CHECK(toy.doc.undoDepth() == undoBefore);
    CHECK(queryjson::documentDigest(toy.doc) == before);
}

TEST_CASE("ACTIVEROUTE: BACK takes a vertex back, OPTIONS changes the layer mid-guide",
          "[pcb][activeroute]")
{
    Toy toy;
    toy.ctx.clearMessages();
    // Nets on the opening line, the guide by mouse: both faces of the same command.
    toy.processor.submit(QStringLiteral("ACTIVEROUTE NET N1 NET N2 NET N3"), /*strict=*/false);
    CHECK(toy.processor.currentRequest().kind == InputKind::Point);

    toy.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 10.0}));
    toy.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 5.0}));
    CHECK(toy.log().contains(QStringLiteral("2 point(s) collected")));

    toy.processor.provideInput(InputValue::makeKeyword(QStringLiteral("BACK")));
    CHECK(toy.log().contains(QStringLiteral("1 point(s) left")));

    // The options of a bundle are given AT THE GESTURE, before it is validated.
    toy.processor.provideInput(InputValue::makeKeyword(QStringLiteral("OPTIONS")));
    CHECK(toy.processor.currentRequest().kind == InputKind::Text);
    toy.processor.provideInput(InputValue::makeText(QStringLiteral("LAYER 32 MODE IGNORE")));
    CHECK(toy.log().contains(
        QStringLiteral("3 net(s) on layer 32, mode IGNORE, gap 0.0000 mm — 1 guide point(s) so far")));

    // One point is not a river: Enter says so and KEEPS the gesture open (nothing
    // is cancelled behind the user's back).
    toy.processor.provideInput(InputValue::makeFinish());
    CHECK(toy.log().contains(QStringLiteral("the guide needs at least two points")));
    CHECK(toy.processor.currentRequest().kind == InputKind::Point);
    CHECK(toy.processor.hasActiveCommand());
    toy.processor.cancelActive();
}

TEST_CASE("ACTIVEROUTE: no net typed and nothing selected is a refusal naming both ways",
          "[pcb][activeroute]")
{
    Toy toy;
    toy.run(QStringLiteral("ACTIVEROUTE"));
    const QString log = toy.log();
    INFO(log.toStdString());
    CHECK(log.contains(QStringLiteral("at least one net")));
    CHECK(log.contains(QStringLiteral("SELECT its copper")));
    CHECK_FALSE(toy.processor.hasActiveCommand());
}

TEST_CASE("a routing gesture says so: the canvas asks the command, not its name",
          "[pcb][activeroute][keymap]")
{
    // The three canvas sites that used to compare the active command's NAME to
    // "PCBROUTE" now ask this predicate (CanvasWidget: key feeding, context menu,
    // Route-menu routing). LINE takes points too and must NOT be one.
    Toy toy;
    toy.ctx.clearMessages();

    toy.processor.submit(QStringLiteral("LINE"), /*strict=*/false);
    REQUIRE(toy.processor.hasActiveCommand());
    CHECK_FALSE(toy.processor.activeCommand()->isRoutingGesture());
    toy.processor.cancelActive();

    toy.processor.submit(QStringLiteral("ACTIVEROUTE"), /*strict=*/false);
    REQUIRE(toy.processor.hasActiveCommand());
    CHECK(toy.processor.activeCommand()->isRoutingGesture());
    toy.processor.cancelActive();

    toy.processor.submit(QStringLiteral("PCBROUTE"), /*strict=*/false);
    REQUIRE(toy.processor.hasActiveCommand());
    CHECK(toy.processor.activeCommand()->isRoutingGesture());
    toy.processor.cancelActive();
}

// ------------------------------------------------------------- the real board

TEST_CASE("ACTIVEROUTE on S5M0PCBA1: the LED bundle, 0 DRC before and after",
          "[pcb][activeroute][board]")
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

    // PCB-POURS-B — the file's GND fill IS copper for PCBDRC now (PcbPourFixture.h):
    // this case proves the ACTIVEROUTE bundle mechanism, so the pours leave the fixture first.
    REQUIRE(removePours(doc) > 0);

    // The bundle: the three LED series-resistor nets of D10 (R114, R115, R116).
    const QStringList nets{QStringLiteral("NetD10_1"), QStringLiteral("NetD10_2"),
                           QStringLiteral("NetD10_4")};

    // The Altium route the board shipped with, measured with the same instrument
    // the report uses (the command's `before` line), so "no longer" is a number.
    pcb::ActiveRouteOptions options;
    for (const QString& n : nets)
        options.nets.push_back(n);
    options.guide = {Vec2d{139.0, 55.8}, Vec2d{139.0, 52.5}};
    options.layer = 1;
    options.mode = pcb::ConflictMode::Stop;

    const pcb::ActiveRouteReport untouched =
        pcb::activeRoute(doc, options, classes, lib, matrix);
    CHECK_FALSE(untouched.ok); // every net is already routed: nothing to do
    CHECK(untouched.netsSkipped == 3);
    const pcb::BundleStats original = untouched.before;
    INFO(QStringLiteral("original: %1 track(s), %2 corner(s), %3 mm")
             .arg(original.tracks)
             .arg(original.corners)
             .arg(original.length)
             .toStdString());
    CHECK(original.tracks == 6);
    CHECK(original.corners == 3);

    // Take the bundle's copper out, then route it along the guide.
    pcb::DeleteReport del;
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKDEL"));
        for (const QString& n : nets)
            del = pcb::deleteCopper(doc, {}, n, /*wholeNet=*/true);
        tx.commit();
    }
    for (const QString& n : nets) {
        const pcb::RatsnestReport rn = pcb::computeRatsnest(doc, n);
        REQUIRE(rn.netsDetail.size() == 1);
        CHECK(rn.netsDetail.front().edges == 1); // one connection to make
    }

    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcBefore.totalViolations() == 0);

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(doc, options, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("S5M0PCBA1")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.netsRouted == 3);
    CHECK(rep.netsRefused == 0);
    CHECK(rep.refusedHops == 0); // the corridor the board left free
    CHECK(rep.measuredHops >= 3);

    // Each lane is on the width the board's own Width rule asks for.
    for (const pcb::ActiveRouteNet& lane : rep.laneDetail) {
        CHECK(lane.widthFound);
        CHECK(lane.width == Approx(0.2));
        CHECK(lane.connected);
        CHECK(lane.edgesAfter == 0);
    }

    // EVERY net is joined, and the DRC says the same thing after.
    for (const QString& n : nets) {
        const pcb::RatsnestReport rn = pcb::computeRatsnest(doc, n);
        REQUIRE(rn.netsDetail.size() == 1);
        CHECK(rn.netsDetail.front().edges == 0);
    }
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcAfter.totalViolations() == 0);
    CHECK(drcAfter.minClearance >= 0.1015); // the board's own closest pair is 4 mil

    // BEFORE / AFTER, the numbers the card asks to be cited: the Altium route and
    // this one, measured by the same function, on the same nets.
    INFO(QStringLiteral("altium: %1 track(s), %2 corner(s), %3 mm — bundle: %4 track(s), %5 "
                        "corner(s), %6 mm")
             .arg(original.tracks)
             .arg(original.corners)
             .arg(original.length)
             .arg(rep.after.tracks)
             .arg(rep.after.corners)
             .arg(rep.after.length)
             .toStdString());
    CHECK(rep.after.tracks == 6);
    CHECK(rep.after.corners == original.corners); // same number of corners
    CHECK(rep.after.length <= original.length + 1e-6); // and not one micron longer
    CHECK(rep.glossRan);
}

TEST_CASE("ACTIVEROUTE on S5M0PCBA1: a net cut in three islands is chained in one gesture",
          "[pcb][activeroute][board]")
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

    // PCB-POURS-B — the file's GND fill IS copper for PCBDRC now (PcbPourFixture.h):
    // this case proves the ACTIVEROUTE via crossing mechanism, so the pours leave the fixture first.
    REQUIRE(removePours(doc) > 0);

    // NetPIC24F_17 carries a long bottom-layer run at y ~ 35.2. Cutting two of
    // its links there leaves SIX islands of copper and exactly two connections
    // missing, both inside the corridor the board's own copper left free — the
    // realistic multi-island gesture: two tracks were removed, put them back.
    const QString net = QStringLiteral("NetPIC24F_17");
    const double before32 = trackLength(doc, net, 32);
    pcb::DeleteReport del;
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKDEL"));
        const EntityId a = trackSpanning(doc, net, 32, 97.2984, 108.6016);
        const EntityId b = trackSpanning(doc, net, 32, 109.1000, 130.0999);
        REQUIRE(a != kInvalidEntityId);
        REQUIRE(b != kInvalidEntityId);
        del = pcb::deleteCopper(doc, {a, b}, QString(), /*wholeNet=*/false);
        tx.commit();
    }
    REQUIRE(del.removed == 2);

    const pcb::RatsnestReport cut = pcb::computeRatsnest(doc, net);
    REQUIRE(cut.netsDetail.size() == 1);
    INFO(QStringLiteral("cut: %1 island(s), %2 edge(s)")
             .arg(cut.netsDetail.front().groups)
             .arg(cut.netsDetail.front().edges)
             .toStdString());
    REQUIRE(cut.netsDetail.front().groups >= 3);
    REQUIRE(cut.netsDetail.front().edges == cut.netsDetail.front().groups - 1);

    pcb::ActiveRouteOptions options;
    options.nets = {net};
    options.guide = {Vec2d{130.0, 35.2}, Vec2d{97.0, 35.2}};
    options.layer = 32;
    options.mode = pcb::ConflictMode::Stop;

    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcBefore.totalViolations() == 0);

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(doc, options, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("S5M0PCBA1")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.netsRouted == 1);
    CHECK(rep.connections == cut.netsDetail.front().edges);
    CHECK(rep.connectionsRouted == rep.connections);
    CHECK(rep.refusedHops == 0);

    // Every lane is named after the net, numbered in its chain, on its rule width
    // and CONNECTED — the ratsnest is what says so.
    for (const pcb::ActiveRouteNet& lane : rep.laneDetail) {
        CHECK(lane.name == net);
        CHECK(lane.connections == rep.connections);
        CHECK(lane.width == Approx(0.2));
        CHECK(lane.connected);
    }
    const pcb::RatsnestReport after = pcb::computeRatsnest(doc, net);
    REQUIRE(after.netsDetail.size() == 1);
    CHECK(after.netsDetail.front().edges == 0);

    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcAfter.totalViolations() == 0);

    // The chain puts back what was cut, measured by the same instrument: the
    // bottom-layer copper is back to its original length.
    CHECK(trackLength(doc, net, 32) == Approx(before32).margin(1e-6));
}

// PCB-POURS-D — A POUR IS NOT A WALL FOR A BUNDLE EITHER.
//
// The corridor of the toy bundle (three nets, guide x = 0 from y = 10 to y = 0) is
// covered by a GND pour. Since PCB-POURS-B a pour IS copper for the probe, so every
// hop of every lane measured "0.0000 mm to net GND (track/fill)" and the bundle was
// refused in STOP and REFUSED HOP BY HOP in PUSHSHOVE ("a COPPER POUR, not a track to
// push"). The fill is still the file's, but it stops where other copper starts: each
// hop is now CARVED, exactly as `pcb::placeSegment` already did for a single track
// (PCB-POURS-C), and the bundle is measured before anything is written.
//
// Both modes are pinned here because the card's question was WHICH semantics a packet
// of lanes gets: the answer is the CARVE, in every mode, and a refusal costs no copper.
TEST_CASE("ACTIVEROUTE carves the pour its corridor crosses instead of refusing it",
          "[pcb][activeroute][polygon]")
{
    Document doc;
    {
        OpenTx tx(doc);
        const double xs[3] = {-0.5, 0.0, 0.5};
        for (int i = 0; i < 3; ++i) {
            const QString net = QStringLiteral("N%1").arg(i + 1);
            addRectPad(doc, Vec2d{xs[i], 10.0}, 0.3, 1, net, QStringLiteral("J1"),
                       QString::number(i + 1));
            addRectPad(doc, Vec2d{xs[i], 0.0}, 0.3, 1, net, QStringLiteral("J2"),
                       QString::number(i + 1));
        }
        // The pour's net has to EXIST for `Z1` to name it: one GND pad, far away.
        addRectPad(doc, Vec2d{6.0, 5.0}, 0.3, 1, QStringLiteral("GND"), QStringLiteral("J9"),
                   QStringLiteral("1"));
    }
    pcb::NetClassSet classes = allNetsClassSet();
    pcb::RuleLibrary lib = libraryWith(0.2, 0.2);
    pcb::ClearanceMatrix matrix;
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib));
    pcb::ZoneRules zr;
    zr.classes = classes;
    zr.rules = lib;
    zr.matrix = matrix;

    // A 6 x 2 mm BAND of GND copper ACROSS the corridor (y = 4..6): every lane
    // crosses it, so the probe measures the fill's own edge at 0.0000 mm — the state
    // the card was opened on. (A lane buried WHOLE inside a pour is the boundary
    // distance's blind spot, named in pcb/Drc.h; a crossing is what a router meets.)
    pcb::ZoneReport pour;
    {
        OpenTx tx(doc);
        const pcb::Ring band{{-3.0, 4.0}, {3.0, 4.0}, {3.0, 6.0}, {-3.0, 6.0}};
        pour = pcb::createZone(doc, zr, QStringLiteral("GND"), 1, band);
    }
    REQUIRE(pour.ok);
    REQUIRE(pour.islands == 1);
    const double fillBefore = pour.fillArea;
    CHECK(fillBefore == Approx(12.0).margin(0.5)); // 6 x 2, minus the pads' holes

    // The corridor really is blocked by the FILL, before anything is written.
    {
        const pcb::ClearanceProbe p =
            pcb::probeSegment(doc, {0.0, 7.0}, {0.0, 3.0}, 0.2, QStringLiteral("N2"), 1, classes,
                              lib, matrix);
        REQUIRE(p.measured);
        CHECK(p.margin < 0.0);
        CHECK(p.netB == QLatin1String("GND"));
        CHECK(std::fabs(p.distance) < 1e-9); // right ON the fill's edge
    }

    // STOP: a pour is not a wall, so the bundle goes through — and nothing is
    // refused, because the only obstacle is copper that can be carved.
    const QString digestBefore = queryjson::documentDigest(doc);
    pcb::ActiveRouteOptions stopMode = toyBundle();
    stopMode.mode = pcb::ConflictMode::Stop;
    pcb::ActiveRouteReport stopped;
    {
        TransactionScope tx(doc, QStringLiteral("ACTIVEROUTE"));
        stopped = pcb::activeRoute(doc, stopMode, classes, lib, matrix);
        if (stopped.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(stopped, QStringLiteral("toy pour")).toStdString());
    REQUIRE(stopped.ok);
    CHECK(stopped.netsRouted == 3);
    CHECK(stopped.refusedHops == 0);  // measured, and none of them is a refusal
    CHECK(stopped.pourHops > 0);      // … they cross a pour that WILL be carved
    CHECK(stopped.carveHops > 0);     // … and the write pass did carve it
    CHECK(stopped.carvedArea > 0.0);
    CHECK(stopped.pourHops >= stopped.carveHops); // a neighbouring hop's cut can cover one
    for (const pcb::ActiveRouteNet& lane : stopped.laneDetail)
        CHECK(lane.connected);

    // The fill PAID: it lost copper exactly where the lanes run, and the board it
    // left behind is clean by its own DRC (the guardrail is re-armed after each carve).
    std::vector<pcb::ZoneIsland> after = pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    double kept = 0.0;
    for (const pcb::ZoneIsland& isl : after)
        kept += isl.area;
    CHECK(kept < fillBefore);
    const pcb::DrcReport drc = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drc.totalViolations() == 0);

    // ONE undo puts the copper AND the fill back: a carve is part of the gesture.
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    CHECK(pcb::zoneFillIslands(doc, QStringLiteral("Z1")).size() == 1);

    // PUSHSHOVE — the default mode of the command — routes the same bundle, and its
    // report accounts for the carve the same way: the negotiation never sees the fill.
    pcb::ActiveRouteOptions shoveMode = toyBundle();
    shoveMode.mode = pcb::ConflictMode::PushShove;
    pcb::ActiveRouteReport shoved;
    {
        TransactionScope tx(doc, QStringLiteral("ACTIVEROUTE"));
        shoved = pcb::activeRoute(doc, shoveMode, classes, lib, matrix);
        if (shoved.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(shoved, QStringLiteral("toy pour")).toStdString());
    REQUIRE(shoved.ok);
    CHECK(shoved.netsRouted == 3);
    CHECK(shoved.carveHops > 0);
    CHECK(shoved.writeRefusals == 0);
    const pcb::DrcReport drcPush = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcPush.totalViolations() == 0);
}

// PCB-POURS-D — A REFUSAL STILL WRITES NOTHING, CARVES INCLUDED.
//
// The carve is part of the candidate, so a hop that meets a pour AND a track is not
// "half done": the pour is one of its obstacles, the router refuses the hop BY NAME
// (the track is not a pour, so the carve would pay for copper that cannot be laid),
// and the fill is left exactly as it was found. In STOP the refusal happens in the
// MEASURE pass, before the first entity is written.
TEST_CASE("ACTIVEROUTE refuses a hop that meets a pour AND a track, and carves nothing",
          "[pcb][activeroute][polygon]")
{
    Document doc;
    {
        OpenTx tx(doc);
        const double xs[3] = {-0.5, 0.0, 0.5};
        for (int i = 0; i < 3; ++i) {
            const QString net = QStringLiteral("N%1").arg(i + 1);
            addRectPad(doc, Vec2d{xs[i], 10.0}, 0.3, 1, net, QStringLiteral("J1"),
                       QString::number(i + 1));
            addRectPad(doc, Vec2d{xs[i], 0.0}, 0.3, 1, net, QStringLiteral("J2"),
                       QString::number(i + 1));
        }
        addRectPad(doc, Vec2d{6.0, 5.0}, 0.3, 1, QStringLiteral("GND"), QStringLiteral("J9"),
                   QStringLiteral("1"));
        // A WALL of another net ACROSS the corridor, inside the pour's band: the hop
        // meets both, and a wall is what push-and-shove cannot displace.
        addTrack(doc, Vec2d{-3.0, 5.0}, Vec2d{3.0, 5.0}, 0.2, 1, QStringLiteral("WALL"));
    }
    pcb::NetClassSet classes = allNetsClassSet();
    pcb::RuleLibrary lib = libraryWith(0.2, 0.2);
    pcb::ClearanceMatrix matrix;
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib));
    pcb::ZoneRules zr;
    zr.classes = classes;
    zr.rules = lib;
    zr.matrix = matrix;
    pcb::ZoneReport pour;
    {
        OpenTx tx(doc);
        const pcb::Ring band{{-3.0, 4.0}, {3.0, 4.0}, {3.0, 6.0}, {-3.0, 6.0}};
        pour = pcb::createZone(doc, zr, QStringLiteral("GND"), 1, band);
    }
    REQUIRE(pour.ok);
    const double fillBefore = pour.fillArea;
    const QString digestBefore = queryjson::documentDigest(doc);

    pcb::ActiveRouteOptions options = toyBundle();
    options.mode = pcb::ConflictMode::Stop;
    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(doc, options, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("toy pour+wall")).toStdString());
    REQUIRE_FALSE(rep.ok);
    CHECK_FALSE(rep.written);
    CHECK(rep.created.empty());
    CHECK(rep.refusedHops > 0);   // the WALL, named
    CHECK(rep.carveHops == 0);    // and not one carve paid for it
    CHECK(rep.error.contains(QStringLiteral("track")));
    // Nothing was written AND nothing was carved: the digest and the fill are the
    // same numbers as before the gesture.
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    double fillAfter = 0.0;
    for (const pcb::ZoneIsland& isl : pcb::zoneFillIslands(doc, QStringLiteral("Z1")))
        fillAfter += isl.area;
    CHECK(fillAfter == Approx(fillBefore).margin(1e-9));
}

// PCB-POURS-D, on the only real board of the project: the SAME LED bundle as the case
// above, but the file's own GND pour stays in the document. `scripts/pcb-activeroute-
// proof.sh` measured 40 PASS / 40 FAIL on this state before the card: every hop of
// every lane answered "0.0000 mm to net GND (track/fill)" and PUSHSHOVE refused the
// fill by contract, so a green milestone and a green pour card were red together.
// What has to hold here: the bundle is laid, EVERY hop that crosses the fill is
// carved (the fill stops at the 0.1016 mm the board's own Clearance rule asks), the
// board's DRC finds nothing, and ONE undo puts the copper AND the fill back.
TEST_CASE("ACTIVEROUTE on S5M0PCBA1: the LED bundle crosses the GND pour and carves it",
          "[pcb][activeroute][polygon][board]")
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
    REQUIRE(pcb::zoneFillIslands(doc, QStringLiteral("Z1")).size() == 3); // the file's fill

    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    REQUIRE(drcBefore.violations.empty());

    const QStringList nets{QStringLiteral("NetD10_1"), QStringLiteral("NetD10_2"),
                           QStringLiteral("NetD10_4")};
    pcb::ActiveRouteOptions options;
    for (const QString& n : nets)
        options.nets.push_back(n);
    options.guide = {Vec2d{139.0, 55.8}, Vec2d{139.0, 52.5}};
    options.layer = 1;
    options.mode = pcb::ConflictMode::PushShove; // the command's own default

    // Take the bundle's copper out: the fill's channel around it is what the file
    // states, and the lanes below run along the corridor the guide names.
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKDEL"));
        for (const QString& n : nets)
            pcb::deleteCopper(doc, {}, n, /*wholeNet=*/true);
        tx.commit();
    }
    double fillBefore = 0.0;
    for (const pcb::ZoneIsland& isl : pcb::zoneFillIslands(doc, QStringLiteral("Z1")))
        fillBefore += isl.area;
    const QString digestBefore = queryjson::documentDigest(doc);

    pcb::ActiveRouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("ACTIVEROUTE"));
        rep = pcb::activeRoute(doc, options, classes, lib, matrix);
        if (rep.ok)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::activeRouteToText(rep, QStringLiteral("S5M0PCBA1")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.netsRouted == 3);
    CHECK(rep.refusedHops == 0);   // the fill is not a wall any more
    CHECK(rep.pourHops > 0);       // six hops cross `Z1`…
    CHECK(rep.carveHops > 0);      // … and the write pass cut the fill under them
    CHECK(rep.carveHops <= rep.pourHops); // a neighbouring hop's cut can cover one
    CHECK(rep.carvedArea > 0.0);
    CHECK(rep.writeRefusals == 0);
    for (const pcb::ActiveRouteNet& lane : rep.laneDetail) {
        CHECK(lane.connected);
        CHECK(lane.width == Approx(0.2));
    }
    for (const QString& n : nets) {
        const pcb::RatsnestReport rn = pcb::computeRatsnest(doc, n);
        REQUIRE(rn.netsDetail.size() == 1);
        CHECK(rn.netsDetail.front().edges == 0);
    }

    // The fill PAID, and the board it left is clean by its own DRC — the very DRC
    // that measures the 288 pours of this board as copper.
    double fillAfter = 0.0;
    for (const pcb::ZoneIsland& isl : pcb::zoneFillIslands(doc, QStringLiteral("Z1")))
        fillAfter += isl.area;
    CHECK(fillAfter < fillBefore);
    // The fill lost what the write pass counted PLUS what the gloss counted: since
    // PCB-POURS-EXPORT the gloss carves a chord that enters a pour instead of refusing
    // it (the writer states the carved `Regions6`, so the carve reaches the file), and
    // all THREE corners straighten — Altium's six segments, 12.2026 mm. Measured:
    // 3.0619 mm² gone, the router's 2.8177 mm² and the chord's 0.2442 mm².
    const double lost = fillBefore - fillAfter;
    CHECK(lost == Approx(rep.carvedArea + rep.gloss.carvedArea).margin(0.03));
    CHECK(rep.gloss.carvedPour == 1);
    CHECK(rep.gloss.refusedPour == 0);
    CHECK(rep.gloss.straightenings == 3);
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    INFO(drcToText(drcAfter, QStringLiteral("S5M0PCBA1")).toStdString());
    CHECK(drcAfter.violations.empty());
    CHECK(drcAfter.minClearance >= 0.1015);

    // ONE undo: the copper and the fill are one step for the operator.
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    double fillUndone = 0.0;
    for (const pcb::ZoneIsland& isl : pcb::zoneFillIslands(doc, QStringLiteral("Z1")))
        fillUndone += isl.area;
    CHECK(fillUndone == Approx(fillBefore).margin(1e-9));
}
