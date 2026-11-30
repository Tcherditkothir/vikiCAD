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
#include "pcb/Ratsnest.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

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

    toy.run(QStringLiteral("ACTIVEROUTE NET N1 NET N2"));
    CHECK(toy.log().contains(QStringLiteral("GUIDE")));
    CHECK(toy.log().contains(QStringLiteral("at least two points")));

    CHECK(toy.doc.undo() == QLatin1String("ACTIVEROUTE"));
    CHECK(queryjson::documentDigest(toy.doc) == before);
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
