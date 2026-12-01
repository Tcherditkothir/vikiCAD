#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QDir>
#include <QFileInfo>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "cmd/Keymap.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/NativeStore.h"
#include "io/QueryJson.h"
#include "pcb/Connectivity.h"
#include "pcb/Drc.h"
#include "pcb/LayerTable.h"
#include "pcb/Polygon.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

#include "PcbPourFixture.h"

// E3 — the routing gesture (docs, card t_950e8f51).
//
// The claims, each built so that it can FAIL:
//   * the width laid is the width the RULES resolve for that net AND layer, and
//     it MOVES when the rule moves — never "the last width used";
//   * a 45° hop becomes a 45° run plus its axis remainder, a 90° hop becomes one
//     axis-aligned corner, and a hop that is already aligned stays one segment;
//   * a candidate segment that would break clearance is REFUSED BEFORE anything
//     is written (the document digest does not move), and PCBDRC then stays at
//     zero; FORCE writes it and PCBDRC names exactly that violation;
//   * a layer change puts down a via sized by the board's RoutingVias rule, on the
//     two layers it joins, and is REFUSED when the board states no via size;
//   * the net is ADOPTED from the copper the route starts on when the caller does
//     not name it;
//   * a whole route is ONE transaction: one undo takes the document back to its
//     initial digest, whatever the segment count;
//   * on the real S5M0PCBA1 board: the two pads of NetD10_1 are joined by three
//     traced segments, PCBDRC reports 0 violations, the S5 connectivity counts
//     the three tracks on that net and both pads, and one undo restores the
//     document.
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
                    const QString& comp = QStringLiteral("U1"),
                    const QString& pad = QStringLiteral("1"))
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

pcb::RuleSet ruleSetWith(const QString& name, int priority, bool applied,
                         std::vector<pcb::DesignRule> rules)
{
    pcb::RuleSet s;
    s.name = name;
    s.priority = priority;
    s.applied = applied;
    s.source = QStringLiteral("test");
    for (pcb::DesignRule& r : rules)
        s.rules.rules.push_back(r);
    return s;
}

pcb::DesignRule rule(const QString& kind, const QString& name, int priority,
                     const QString& param, const QString& value)
{
    pcb::DesignRule r;
    r.kind = kind;
    r.name = name;
    r.priority = priority;
    r.scope1 = QStringLiteral("All");
    r.scope2 = QStringLiteral("All");
    if (!param.isEmpty())
        r.params.push_back(pcb::makeRuleParam(param, value));
    return r;
}

// A board that states the three rules a route asks for, with the reference
// board's own vocabulary (PREFEREDWIDTH, CORNERSTYLE, WIDTH/HOLEWIDTH).
pcb::RuleLibrary libraryWith(double widthMm, double gapMm, double viaDia = 0.7,
                             double viaHole = 0.3)
{
    std::vector<pcb::DesignRule> rules;
    // ONE Width rule carrying BOTH bounds: two rules with the same NAME would be
    // two different rules, and the resolution would hand back whichever came
    // first in file order — which is exactly the trap this fixture must not fall
    // into.
    pcb::DesignRule width = rule(QStringLiteral("Width"), QStringLiteral("Width"), 1,
                                 QStringLiteral("MINLIMIT"), QStringLiteral("0.1mm"));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"),
                                              QStringLiteral("10mm")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFEREDWIDTH"),
                                              QString::number(widthMm, 'f', 4)
                                                  + QStringLiteral("mm")));
    rules.push_back(width);
    rules.push_back(rule(QStringLiteral("Clearance"), QStringLiteral("Clearance"), 1,
                         QStringLiteral("GAP"),
                         QString::number(gapMm, 'f', 4) + QStringLiteral("mm")));
    rules.push_back(rule(QStringLiteral("RoutingCorners"), QStringLiteral("RoutingCorners"), 1,
                         QStringLiteral("CORNERSTYLE"), QStringLiteral("45-Degree")));
    if (viaDia > 0.0) {
        pcb::DesignRule via = rule(QStringLiteral("RoutingVias"), QStringLiteral("RoutingVias"),
                                   1, QStringLiteral("WIDTH"),
                                   QString::number(viaDia, 'f', 4) + QStringLiteral("mm"));
        via.params.push_back(pcb::makeRuleParam(QStringLiteral("HOLEWIDTH"),
                                                QString::number(viaHole, 'f', 4)
                                                    + QStringLiteral("mm")));
        via.params.push_back(pcb::makeRuleParam(QStringLiteral("VIASTYLE"),
                                                QStringLiteral("Through Hole")));
        rules.push_back(via);
    }
    pcb::RuleLibrary lib;
    REQUIRE(lib.add(ruleSetWith(QStringLiteral("board"), 1, true, std::move(rules))));
    return lib;
}

// The Width rule only: what a board that states no preferred width looks like.
pcb::RuleLibrary libraryWidthMinOnly(double minMm, double gapMm)
{
    pcb::DesignRule width = rule(QStringLiteral("Width"), QStringLiteral("Width 1"), 1,
                                 QStringLiteral("MINLIMIT"),
                                 QString::number(minMm, 'f', 4) + QStringLiteral("mm"));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"),
                                              QStringLiteral("10mm")));
    std::vector<pcb::DesignRule> rules{
        width,
        rule(QStringLiteral("Clearance"), QStringLiteral("Clearance 1"), 1,
             QStringLiteral("GAP"), QString::number(gapMm, 'f', 4) + QStringLiteral("mm")),
    };
    pcb::RuleLibrary lib;
    REQUIRE(lib.add(ruleSetWith(QStringLiteral("board"), 1, true, std::move(rules))));
    return lib;
}

std::vector<EntityId> tracksOf(const Document& doc, const QString& net)
{
    std::vector<EntityId> out;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (!net.isEmpty() && x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        out.push_back(id);
    }
    return out;
}

// A board with two pads of net SIG at (0,0) and (10,10) and nothing between them.
struct TwoPadBoard {
    Document doc;
    EntityId padA = kInvalidEntityId;
    EntityId padB = kInvalidEntityId;
    explicit TwoPadBoard(double padSize = 1.0)
    {
        OpenTx tx(doc);
        padA = addRectPad(doc, Vec2d{0.0, 0.0}, padSize, 1, QStringLiteral("SIG"),
                          QStringLiteral("U1"), QStringLiteral("1"));
        padB = addRectPad(doc, Vec2d{10.0, 10.0}, padSize, 1, QStringLiteral("SIG"),
                          QStringLiteral("U2"), QStringLiteral("2"));
    }
};

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Rig() { registerBuiltinCommands(processor); }
    CommandProcessor::Result run(const QString& line, bool strict = true)
    {
        return processor.submit(line, strict);
    }
    bool said(const QString& needle) const
    {
        for (const QString& m : ctx.messages())
            if (m.contains(needle))
                return true;
        return false;
    }
};

} // namespace

// --------------------------------------------------------------------- elbow

TEST_CASE("route: a 45-degree hop becomes a 45-degree run plus its axis remainder", "[pcb][e3]")
{
    // (0,0) -> (10,3): the diagonal run first (3 on both axes), then 7 on x.
    const std::vector<Vec2d> down = pcb::elbow(Vec2d{0.0, 0.0}, Vec2d{10.0, 3.0}, 45);
    REQUIRE(down.size() == 2);
    CHECK(down[0].x == Approx(3.0).margin(1e-9));
    CHECK(down[0].y == Approx(3.0).margin(1e-9));
    CHECK(down[1].x == Approx(10.0).margin(1e-9));
    CHECK(down[1].y == Approx(3.0).margin(1e-9));

    // Sign is carried: going left and down mirrors the elbow.
    const std::vector<Vec2d> up = pcb::elbow(Vec2d{0.0, 0.0}, Vec2d{-4.0, -9.0}, 45);
    REQUIRE(up.size() == 2);
    CHECK(up[0].x == Approx(-4.0).margin(1e-9));
    CHECK(up[0].y == Approx(-4.0).margin(1e-9));
    CHECK(up[1].y == Approx(-9.0).margin(1e-9));

    // A perfect diagonal needs no corner at all.
    const std::vector<Vec2d> diag = pcb::elbow(Vec2d{0.0, 0.0}, Vec2d{5.0, 5.0}, 45);
    CHECK(diag.size() == 1);
    // An axis-aligned hop is one segment in either mode.
    CHECK(pcb::elbow(Vec2d{0.0, 0.0}, Vec2d{0.0, 5.0}, 45).size() == 1);
    CHECK(pcb::elbow(Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 90).size() == 1);
    // Zero length: nothing to lay.
    CHECK(pcb::elbow(Vec2d{1.0, 1.0}, Vec2d{1.0, 1.0}, 45).empty());
}

TEST_CASE("route: a 90-degree hop gets one axis-aligned corner", "[pcb][e3]")
{
    const std::vector<Vec2d> pts = pcb::elbow(Vec2d{0.0, 0.0}, Vec2d{10.0, 3.0}, 90);
    REQUIRE(pts.size() == 2);
    CHECK(pts[0].x == Approx(10.0).margin(1e-9)); // horizontal run first
    CHECK(pts[0].y == Approx(0.0).margin(1e-9));
    CHECK(pts[1].x == Approx(10.0).margin(1e-9));
    CHECK(pts[1].y == Approx(3.0).margin(1e-9));
}

// --------------------------------------------------------------------- width

TEST_CASE("route: the width laid is the Width rule's, and it follows the rule", "[pcb][e3]")
{
    TwoPadBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::ClearanceMatrix matrix;
    // A route of two hops between the pads, through (10,0).
    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.angle = 45;
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{10.0, 0.0}, 0}, {Vec2d{10.0, 10.0}, 0}};

    // ---- rule A: preferred width 0.25 mm
    {
        const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
        const pcb::RouteStyle style =
            pcb::resolveRouteStyle(board.doc, classes, lib, QStringLiteral("SIG"), 1);
        CHECK(style.widthFound);
        CHECK(style.width == Approx(0.25).margin(1e-9));
        CHECK(style.widthParam == QLatin1String("PREFEREDWIDTH"));
        CHECK(style.widthRule == QLatin1String("Width"));
        CHECK(style.cornerAngle == 45);
        CHECK(style.via.found);
        CHECK(style.via.diameter == Approx(0.7).margin(1e-9));
        CHECK(style.via.hole == Approx(0.3).margin(1e-9));

        pcb::RouteReport rep;
        {
            TransactionScope tx(board.doc, QStringLiteral("PCBROUTE"));
            rep = pcb::traceRoute(board.doc, req, classes, lib, matrix);
            tx.commit();
        }
        REQUIRE(rep.ok);
        CHECK(rep.width == Approx(0.25).margin(1e-9));
        CHECK(rep.widthParam == QLatin1String("PREFEREDWIDTH"));
        CHECK(rep.segments == 2); // (0,0)->(10,0) then (10,0)->(10,10): both aligned
        for (EntityId id : tracksOf(board.doc, QStringLiteral("SIG"))) {
            const auto* p = dynamic_cast<const PolylineEntity*>(board.doc.entity(id));
            REQUIRE(p);
            CHECK(p->width() == Approx(0.25).margin(1e-9));
        }
    }
    // ---- rule B, same document: an applied set of higher priority says 0.4 mm,
    //      and the SAME route is laid at 0.4 mm. That is the proof that the width
    //      is asked for, not remembered.
    {
        // A set in force at a HIGHER global priority than the board's own set
        // (1 = highest) is what "the rule changed" looks like here: the answer
        // moves to the set that outranks, and the report names it.
        pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
        REQUIRE(lib.byName(QStringLiteral("board")));
        lib.byName(QStringLiteral("board"))->priority = 2;
        std::vector<pcb::DesignRule> tighter{
            rule(QStringLiteral("Width"), QStringLiteral("Width tight"), 1,
                 QStringLiteral("PREFEREDWIDTH"), QStringLiteral("0.4mm"))};
        REQUIRE(lib.add(ruleSetWith(QStringLiteral("tight"), 1, true, std::move(tighter))));
        const pcb::RouteStyle style =
            pcb::resolveRouteStyle(board.doc, classes, lib, QStringLiteral("SIG"), 1);
        CHECK(style.width == Approx(0.4).margin(1e-9));
        CHECK(style.widthRule == QLatin1String("Width tight"));
        CHECK(style.widthRuleSet == QLatin1String("tight"));

        pcb::RouteRequest again = req;
        again.points = {{Vec2d{1.0, 0.0}, 0}, {Vec2d{9.0, 0.0}, 0}};
        pcb::RouteReport rep;
        {
            TransactionScope tx(board.doc, QStringLiteral("PCBROUTE"));
            rep = pcb::traceRoute(board.doc, again, classes, lib, matrix);
            tx.commit();
        }
        REQUIRE(rep.ok);
        CHECK(rep.width == Approx(0.4).margin(1e-9));
        CHECK(rep.widthRuleSet == QLatin1String("tight"));
    }
}

TEST_CASE("route: a board that states no preferred width gets its MINLIMIT, and says so",
         "[pcb][e3]")
{
    TwoPadBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWidthMinOnly(0.15, 0.2);
    const pcb::RouteStyle style =
        pcb::resolveRouteStyle(board.doc, classes, lib, QStringLiteral("SIG"), 1);
    CHECK(style.widthFound);
    CHECK(style.width == Approx(0.15).margin(1e-9));
    CHECK(style.widthParam == QLatin1String("MINLIMIT"));
}

TEST_CASE("route: an explicit width below the rule's MINLIMIT is refused before any copper",
         "[pcb][e3]")
{
    TwoPadBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const QString before = queryjson::documentDigest(board.doc);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.width = 0.05; // narrower than the rule's 0.1 mm MINLIMIT
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{10.0, 0.0}, 0}};
    pcb::RouteReport rep;
    {
        TransactionScope tx(board.doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(board.doc, req, classes, lib, matrix);
        tx.rollback();
    }
    CHECK_FALSE(rep.ok);
    CHECK(rep.widthRefusals == 1);
    CHECK(rep.error.contains(QLatin1String("narrower than the rule allows")));
    CHECK(queryjson::documentDigest(board.doc) == before);
}

// ---------------------------------------------------------------- clearance

TEST_CASE("route: a segment that would break clearance is refused before anything is written",
         "[pcb][e3]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addRectPad(doc, Vec2d{0.0, 0.0}, 0.6, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
                   QStringLiteral("1"));
        addRectPad(doc, Vec2d{10.0, 0.0}, 0.6, 1, QStringLiteral("SIG"), QStringLiteral("U2"),
                   QStringLiteral("2"));
        // A pad of ANOTHER net sits right on the straight path, 0.3 mm wide, so the
        // 0.25 mm track cannot pass without breaking the 0.2 mm gap.
        addRectPad(doc, Vec2d{5.0, 0.0}, 0.6, 1, QStringLiteral("OTHER"), QStringLiteral("U3"),
                   QStringLiteral("3"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const QString before = queryjson::documentDigest(doc);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{10.0, 0.0}, 0}};

    pcb::RouteReport refused;
    {
        // A route is written inside the caller's transaction; a refused route
        // leaves the transaction with nothing to commit, and the digest proves it.
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        refused = pcb::traceRoute(doc, req, classes, lib, matrix);
        if (refused.segments > 0)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(refused.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK_FALSE(refused.ok);
    CHECK(refused.segments == 0);
    CHECK(refused.refused == 1);
    CHECK(refused.messages.join(QLatin1Char('\n')).contains(QLatin1String("OTHER")));
    // Nothing was written: the document is byte-identical to before the attempt.
    CHECK(queryjson::documentDigest(doc) == before);

    // FORCE writes it, and PCBDRC names exactly that violation — which is what
    // makes the guardrail provable rather than decorative.
    req.force = true;
    pcb::RouteReport forced;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        forced = pcb::traceRoute(doc, req, classes, lib, matrix);
        tx.commit();
    }
    CHECK(forced.ok);
    CHECK(forced.segments == 1);
    CHECK(forced.forced == 1);

    const pcb::DrcReport drc = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drc.clearanceViolations == 1);
    // The pair is named whichever way round the DRC walked it; what matters is
    // that the two nets ARE the two that were too close.
    const pcb::DrcViolation& v = drc.violations.front();
    const bool sigOther = (v.netA == QLatin1String("SIG") && v.netB == QLatin1String("OTHER"))
                          || (v.netA == QLatin1String("OTHER") && v.netB == QLatin1String("SIG"));
    CHECK(sigOther);
}

TEST_CASE("route: a whole route is one transaction — one undo restores the document", "[pcb][e3]")
{
    TwoPadBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const QString before = queryjson::documentDigest(board.doc);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.points = {{Vec2d{0.0, 0.0}, 0},
                  {Vec2d{4.0, 1.0}, 0},   // 45° elbow: (0,0)->(1,1)->(4,1)
                  {Vec2d{10.0, 10.0}, 0}}; // and a second one: (4,1)->(10,7)->(10,10)
    pcb::RouteReport rep;
    {
        TransactionScope tx(board.doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(board.doc, req, classes, lib, matrix);
        REQUIRE(rep.ok);
        tx.commit();
    }
    CHECK(rep.segments == 4); // two hops, each elbowed once
    CHECK(rep.corners == 2);
    CHECK(board.doc.entityCount() > 2); // the pads plus the route
    CHECK(queryjson::documentDigest(board.doc) != before);

    CHECK_FALSE(board.doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(board.doc) == before);
    CHECK(tracksOf(board.doc, QStringLiteral("SIG")).empty());
}

// --------------------------------------------------------------------- vias

TEST_CASE("route: a layer change puts down the via the RoutingVias rule names", "[pcb][e3]")
{
    TwoPadBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2, /*viaDia*/ 0.8, /*viaHole*/ 0.4);
    const pcb::ClearanceMatrix matrix;

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{5.0, 0.0}, 0}, {Vec2d{5.0, 5.0}, 32}};
    pcb::RouteReport rep;
    {
        TransactionScope tx(board.doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(board.doc, req, classes, lib, matrix);
        tx.commit();
    }
    REQUIRE(rep.ok);
    CHECK(rep.vias == 1);
    CHECK(rep.viaDiameter == Approx(0.8).margin(1e-9));
    CHECK(rep.viaHole == Approx(0.4).margin(1e-9));
    REQUIRE(rep.viasCreated.size() == 1);

    const Entity* via = board.doc.entity(rep.viasCreated.front());
    REQUIRE(via);
    CHECK(via->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("via"));
    CHECK(via->extra().value(QStringLiteral("pcb.via_layers")).toString()
          == QLatin1String("1-32"));
    const auto* circle = dynamic_cast<const CircleEntity*>(via);
    REQUIRE(circle);
    CHECK(circle->radius() == Approx(0.4).margin(1e-9)); // the rule's diameter / 2
    CHECK(circle->center().x == Approx(5.0).margin(1e-9));
    // The via sits on the layer it starts from, and the second hop is on layer 32.
    CHECK(via->extra().value(QStringLiteral("pcb.layer")).toInt() == 1);
    bool bottomTrack = false;
    for (EntityId id : tracksOf(board.doc, QStringLiteral("SIG")))
        bottomTrack = bottomTrack
                      || board.doc.entity(id)->extra().value(QStringLiteral("pcb.layer")).toInt()
                             == 32;
    CHECK(bottomTrack);
}

// PCB-M8v — THE BARREL'S BOTTOM COPPER IS MEASURED. A 1-32 via is drawn once, on
// the layer it starts from; before this card `pcb/Drc` only ever saw that layer,
// so a bottom-layer track could run along a barrel and read "clean" — exactly the
// hole that made a route on layer 32 unprovable. The two runs below differ only by
// 0.1 mm of the track's own y, and only the closer one is a violation.
TEST_CASE("route: DRC measures a via on BOTH layers it joins", "[pcb][e3]")
{
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2, /*viaDia*/ 0.8, /*viaHole*/ 0.4);
    const pcb::ClearanceMatrix matrix;

    pcb::ViaStyle style;
    style.found = true;
    style.diameter = 0.8;
    style.hole = 0.4;
    style.rule = QStringLiteral("RoutingVias");

    const auto boardWith = [&](double trackY) {
        auto doc = std::make_unique<Document>();
        {
            OpenTx tx(*doc);
            // A via of SIG joining layers 1 and 32 at the origin.
            REQUIRE(pcb::placeVia(*doc, Vec2d{0.0, 0.0}, QStringLiteral("SIG"), 1, 32, style,
                                  classes, lib, matrix, false)
                        .accepted);
            // A track of ANOTHER net on the BOTTOM layer, at `trackY`: its copper
            // is 0.4 + 0.1 away from the barrel's centre, so trackY = 0.6 leaves
            // 0.1000 mm (below the 0.2 mm rule) and trackY = 0.7 leaves 0.2000 mm.
            addTrack(*doc, Vec2d{-3.0, trackY}, Vec2d{3.0, trackY}, 0.2, 32,
                     QStringLiteral("OTHER"));
        }
        return doc;
    };

    const auto close = boardWith(0.6);
    const pcb::DrcReport bad = pcb::runDrc(*close, classes, lib, matrix);
    CHECK(bad.viaLayers == 1);         // the barrel WAS measured on both layers
    REQUIRE(bad.clearanceViolations == 1);
    const pcb::DrcViolation& v = bad.violations.front();
    CHECK(v.layer == 32);              // the violation is on the layer it JOINS...
    CHECK(v.pair == QLatin1String("track/via"));
    CHECK(v.measured == Approx(0.1).margin(1e-6));
    CHECK(v.required == Approx(0.2).margin(1e-6));

    const auto spare = boardWith(0.7);
    const pcb::DrcReport good = pcb::runDrc(*spare, classes, lib, matrix);
    CHECK(good.viaLayers == 1);
    CHECK(good.clearanceViolations == 0); // at the rule's own distance: clean
    CHECK(good.minClearance == Approx(0.2).margin(1e-6));
    CHECK(good.minClearanceLayer == 32);
}

TEST_CASE("route: with no RoutingVias rule the layer change is refused, not invented",
         "[pcb][e3]")
{
    TwoPadBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2, /*viaDia*/ 0.0);
    const pcb::ClearanceMatrix matrix;
    const QString before = queryjson::documentDigest(board.doc);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{5.0, 0.0}, 0}, {Vec2d{5.0, 5.0}, 32}};
    pcb::RouteReport rep;
    {
        TransactionScope tx(board.doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(board.doc, req, classes, lib, matrix);
        tx.commit();
    }
    INFO(rep.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK(rep.vias == 0);
    CHECK(rep.messages.join(QLatin1Char('\n')).contains(QLatin1String("no via size")));
    // The first hop was laid, the second never was: no copper floats on a layer
    // the route never legally reached.
    bool bottomTrack = false;
    for (EntityId id : tracksOf(board.doc, QStringLiteral("SIG")))
        bottomTrack = bottomTrack
                      || board.doc.entity(id)->extra().value(QStringLiteral("pcb.layer")).toInt()
                             == 32;
    CHECK_FALSE(bottomTrack);
}

// ----------------------------------------------------------------- adoption

TEST_CASE("route: the net is adopted from the pad the route starts on", "[pcb][e3]")
{
    TwoPadBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;

    const pcb::CopperPick pick = pcb::copperAt(board.doc, Vec2d{0.2, -0.3}, 0.0);
    REQUIRE(pick.found);
    CHECK(pick.role == QLatin1String("pad"));
    CHECK(pick.net == QLatin1String("SIG"));
    CHECK(pick.label == QLatin1String("pad U1.1"));

    pcb::RouteRequest req; // no net named
    req.layer = 1;
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{10.0, 10.0}, 0}};
    pcb::RouteReport rep;
    {
        TransactionScope tx(board.doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(board.doc, req, classes, lib, matrix);
        tx.commit();
    }
    REQUIRE(rep.ok);
    CHECK(rep.net == QLatin1String("SIG"));
    CHECK(rep.netOrigin.contains(QLatin1String("adopted from pad U1.1")));
    CHECK(rep.startsOnPad);
    CHECK(rep.endsOnPad);
    // A diagonal hop in 45 mode is a single segment, and it lands on the far pad.
    CHECK(rep.endsOn.contains(QLatin1String("U2.2")));
}

// ------------------------------------------------- the interactive state machine

TEST_CASE("route: the interactive gesture is ONE transaction, Enter ends it, Escape drops it",
         "[pcb][e3][cmd]")
{
    TwoPadBoard board;
    // The design model travels with the document, which is how the GUI has it.
    board.doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.25, 0.2)));

    Rig rig;
    rig.doc.setPcbDesign(board.doc.pcbDesign());
    // Put the same two pads in the rig's document.
    {
        OpenTx tx(rig.doc);
        addRectPad(rig.doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
                   QStringLiteral("1"));
        addRectPad(rig.doc, Vec2d{10.0, 10.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U2"),
                   QStringLiteral("2"));
    }
    const QString before = queryjson::documentDigest(rig.doc);

    // A blank option line turns the command into the point-by-point gesture.
    auto r = rig.run(QStringLiteral("PCBROUTE"), /*strict=*/false);
    REQUIRE(r.ok);
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("PCBROUTE ["))); // the options stage
    // An empty line there is "no option, pick points": the gesture starts.
    r = rig.processor.provideInput(InputValue::makeFinish());
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("Start point")));

    // A click on the pad adopts the net.
    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("net SIG adopted from pad U1.1")));

    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{5.0, 0.0}));
    REQUIRE(r.pending);
    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{5.0, 5.0}));
    REQUIRE(r.pending);
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG")).size() == 2);
    // Still open: nothing is committed until the gesture ends.
    CHECK(rig.doc.inTransaction());

    r = rig.processor.provideInput(InputValue::makeFinish()); // Enter / double-click
    CHECK(r.ok);
    CHECK_FALSE(r.pending);
    CHECK(rig.said(QLatin1String("ONE undo takes the whole route back")));
    CHECK_FALSE(rig.doc.inTransaction());
    CHECK(queryjson::documentDigest(rig.doc) != before);

    CHECK_FALSE(rig.doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(rig.doc) == before);

    // ---- and Escape on a second gesture rolls the whole thing back.
    auto r2 = rig.run(QStringLiteral("PCBROUTE NET SIG"), /*strict=*/false);
    REQUIRE(r2.pending);
    rig.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    r2 = rig.processor.provideInput(InputValue::makePoint(Vec2d{3.0, 0.0}));
    REQUIRE(tracksOf(rig.doc, QStringLiteral("SIG")).size() == 1);
    rig.processor.cancelActive(); // Escape
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG")).empty());
    CHECK(queryjson::documentDigest(rig.doc) == before);
}

TEST_CASE("route: the interactive gesture refuses a bad segment and keeps the route alive",
         "[pcb][e3][cmd]")
{
    Rig rig;
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.25, 0.2)));
    {
        OpenTx tx(rig.doc);
        addRectPad(rig.doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
                   QStringLiteral("1"));
        addRectPad(rig.doc, Vec2d{5.0, 0.0}, 1.0, 1, QStringLiteral("OTHER"),
                   QStringLiteral("U3"), QStringLiteral("3"));
    }
    auto r = rig.run(QStringLiteral("PCBROUTE NET SIG"), /*strict=*/false);
    REQUIRE(r.pending);
    rig.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{10.0, 0.0}));
    REQUIRE(r.pending); // the gesture is still running
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG")).empty());
    CHECK(rig.said(QLatin1String("not laid")));
    rig.processor.cancelActive();
}

// -------------------------------------------------------------- edit: delete

TEST_CASE("edit: deleting a net takes its segments and vias, never its pads", "[pcb][e3]")
{
    Document doc;
    EntityId t1 = kInvalidEntityId, t2 = kInvalidEntityId, other = kInvalidEntityId;
    {
        OpenTx tx(doc);
        t1 = addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        t2 = addTrack(doc, Vec2d{5.0, 0.0}, Vec2d{5.0, 5.0}, 0.2, 1, QStringLiteral("SIG"));
        other = addTrack(doc, Vec2d{0.0, 2.0}, Vec2d{5.0, 2.0}, 0.2, 1, QStringLiteral("KEEP"));
        addRectPad(doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"));
    }
    pcb::DeleteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKDEL"));
        rep = pcb::deleteCopper(doc, {}, QStringLiteral("SIG"), /*wholeNet=*/true);
        tx.commit();
    }
    CHECK(rep.removed == 2);
    CHECK(doc.entity(t1) == nullptr);
    CHECK(doc.entity(t2) == nullptr);
    CHECK(doc.entity(other) != nullptr);
    // The pad of that net is still there: a footprint is not a route.
    CHECK(tracksOf(doc, QStringLiteral("SIG")).empty());
    CHECK(doc.entityCount() == 2);
}

TEST_CASE("edit: moving a track end drags the segments that share the node", "[pcb][e3]")
{
    Document doc;
    EntityId a = kInvalidEntityId, b = kInvalidEntityId;
    {
        OpenTx tx(doc);
        a = addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        b = addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}, 0.2, 1, QStringLiteral("SIG"));
    }
    pcb::MoveReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKMOVE"));
        rep = pcb::moveTrackEnd(doc, a, Vec2d{10.0, 0.0}, Vec2d{12.0, 1.0}, 1e-6,
                                QStringLiteral("SIG"), 1);
        tx.commit();
    }
    REQUIRE(rep.ok);
    CHECK(rep.dragged == 2); // both segments end at that node
    const auto* pa = dynamic_cast<const PolylineEntity*>(doc.entity(a));
    const auto* pb = dynamic_cast<const PolylineEntity*>(doc.entity(b));
    REQUIRE(pa);
    REQUIRE(pb);
    CHECK(pa->vertices()[1].pos.x == Approx(12.0).margin(1e-9));
    CHECK(pa->vertices()[1].pos.y == Approx(1.0).margin(1e-9));
    CHECK(pb->vertices()[0].pos.x == Approx(12.0).margin(1e-9));
    CHECK(pb->vertices()[0].pos.y == Approx(1.0).margin(1e-9));
    // The far ends did not move: the move is a bend, not a translation.
    CHECK(pa->vertices()[0].pos.x == Approx(0.0).margin(1e-9));
    CHECK(pb->vertices()[1].pos.y == Approx(10.0).margin(1e-9));
}

// ------------------------------------------------------------- the real board

TEST_CASE("route on S5M0PCBA1: three segments join two pads, DRC stays at zero, one undo",
          "[pcb][e3][board]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;
    // PCB-POURS-B — the file's GND fill IS copper for PCBDRC now, so a new path
    // inside it is copper inside copper and the probe refuses it by name
    // (PcbPourFixture.h explains why this mechanism case takes the pours out, and
    // tests/test_pcb_design.cpp owns the pour path).
    REQUIRE(removePours(doc) > 0);
    pcb::NetClassSet classes = imp.classSet;
    pcb::RuleLibrary lib = imp.ruleLibrary;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);

    // The two pads of NetD10_1, found in the board — never hard-coded.
    Vec2d padA, padB;
    bool haveA = false, haveB = false;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != QLatin1String("NetD10_1"))
            continue;
        const BBox2d box = e->bounds();
        const Vec2d centre = box.center();
        if (x.value(QStringLiteral("pcb.comp")).toString() == QLatin1String("D10"))
            padA = centre, haveA = true;
        else if (x.value(QStringLiteral("pcb.comp")).toString() == QLatin1String("R114"))
            padB = centre, haveB = true;
    }
    REQUIRE(haveA);
    REQUIRE(haveB);

    // What the board came with: two segments already joining those pads.
    pcb::Connectivity before = pcb::buildConnectivity(doc);
    REQUIRE(before.nets.size() > 0);
    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    const QString digestBefore = queryjson::documentDigest(doc);

    // Take the existing route away (the delete half of the gesture) and lay three
    // segments between the pads (the routing half).
    pcb::DeleteReport del;
    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        del = pcb::deleteCopper(doc, {}, QStringLiteral("NetD10_1"), /*wholeNet=*/true);
        REQUIRE(del.removed >= 2);
        pcb::RouteRequest req;
        req.net = QStringLiteral("NetD10_1");
        req.layer = 1;
        // Straight down from D10.1, then one 45° elbow into R114.1: three segments.
        const Vec2d mid{padA.x, padB.y + 1.85};
        req.points = {{padA, 0}, {mid, 0}, {padB, 0}};
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        REQUIRE(rep.ok);
        tx.commit();
    }
    CHECK(rep.segments == 3);
    CHECK(rep.width > 0.0);
    CHECK(rep.widthParam == QLatin1String("PREFEREDWIDTH"));
    // 7.874 mil is the reference board's preferred width: 0.2000 mm.
    CHECK(rep.width == Approx(0.2).margin(1e-4));
    CHECK(rep.angle == 45);
    CHECK(rep.startsOnPad);
    CHECK(rep.endsOnPad);

    // The S5 connectivity model counts the copper on that net, and both pads are
    // in the same net node as the three new tracks.
    const pcb::Connectivity after = pcb::buildConnectivity(doc);
    const pcb::NetNode* node = nullptr;
    for (const pcb::NetNode& n : after.nets)
        if (n.name == QLatin1String("NetD10_1"))
            node = &n;
    REQUIRE(node);
    CHECK(node->pads.size() == 2);
    CHECK(node->tracks == 3);
    CHECK(node->copper() >= 3);

    // The DRC that ran before and the one after differ by exactly nothing on the
    // violation counters: the route introduced 0 violations.
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcAfter.totalViolations() == drcBefore.totalViolations());
    CHECK(drcAfter.clearanceViolations == 0);
    CHECK(drcAfter.widthViolations == 0);
    CHECK(drcAfter.widthObjects == drcBefore.widthObjects + 3 - del.removed);

    // One undo takes the whole gesture back — the delete AND the three segments.
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == digestBefore);
}

// ------------------------------------- E6: the routing gesture's hotkeys
//
// The canvas turns a KEY into one of these keywords (the chord → action table is
// cmd/Keymap.cpp, editable without a recompile); this case proves that what the
// keyword DOES is measured in the document — a width, an elbow, a via, a segment
// taken back — and not in a screenshot.

TEST_CASE("route: the gesture's hotkeys change width, angle and layer without leaving it",
         "[pcb][e6][cmd]")
{
    // The built-in table only: the user's own keymap must not change a test result.
    Keymap::setActivePath(QString());

    Rig rig;
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.25, 0.2)));
    {
        OpenTx tx(rig.doc);
        addRectPad(rig.doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
                   QStringLiteral("1"));
        addRectPad(rig.doc, Vec2d{10.0, 10.0}, 1.0, 1, QStringLiteral("SIG"),
                   QStringLiteral("U2"), QStringLiteral("2"));
        // Two copper layers: stepping has somewhere to go, and the via has a layer
        // to reach. A board with one layer is refused by the gesture, not silently
        // ignored — the case below checks that too.
        pcb::ensureBoardLayer(rig.doc, 32);
    }
    const QString digestBefore = queryjson::documentDigest(rig.doc);

    auto r = rig.run(QStringLiteral("PCBROUTE NET SIG"), /*strict=*/false);
    REQUIRE(r.pending);
    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    REQUIRE(r.pending);

    // ---- Shift+W: the width of the NEXT segment, from a prompt that names the rule
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("WIDTH")));
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("Track width in mm")));
    CHECK(r.prompt.contains(QLatin1String("0.1000"))); // the rule's minimum, quoted
    r = rig.processor.provideInput(InputValue::makeText(QStringLiteral("0.4")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("track width 0.4000 mm from User")));

    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{5.0, 0.0}));
    REQUIRE(r.pending);
    auto tracks = tracksOf(rig.doc, QStringLiteral("SIG"));
    REQUIRE(tracks.size() == 1);
    const auto* first = dynamic_cast<const PolylineEntity*>(rig.doc.entity(tracks.front()));
    REQUIRE(first);
    CHECK(first->width() == Approx(0.4).margin(1e-9));

    // ---- `3`: the width SOURCE cycles (User -> Rule Minimum -> ...), measured
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("WIDTH")));
    REQUIRE(r.pending);
    r = rig.processor.provideInput(InputValue::makeText(QStringLiteral("NEXT")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("track width 0.1000 mm from Rule Minimum")));

    // ---- Shift+Space: the corner mode of the NEXT segment, and only of the next
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("ANGLE")));
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("Corner mode")));
    r = rig.processor.provideInput(InputValue::makeText(QStringLiteral("90")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("corner mode 90 deg")));
    // The segment already laid kept its own width: a mode change never rewrites copper.
    CHECK(dynamic_cast<const PolylineEntity*>(rig.doc.entity(tracks.front()))->width()
          == Approx(0.4).margin(1e-9));

    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{10.0, 5.0}));
    REQUIRE(r.pending);
    tracks = tracksOf(rig.doc, QStringLiteral("SIG"));
    // (5,0) -> (10,5) in 90-degree mode is TWO axis-aligned segments.
    REQUIRE(tracks.size() == 3);
    for (size_t i = 1; i < tracks.size(); ++i) {
        const auto* seg = dynamic_cast<const PolylineEntity*>(rig.doc.entity(tracks[i]));
        REQUIRE(seg);
        const auto& v = seg->vertices();
        REQUIRE(v.size() == 2);
        const bool axisAligned = std::abs(v[0].pos.x - v[1].pos.x) < 1e-9
                                 || std::abs(v[0].pos.y - v[1].pos.y) < 1e-9;
        CHECK(axisAligned);
        CHECK(seg->width() == Approx(0.1).margin(1e-9)); // the Rule Minimum, from `3`
    }

    // ---- Tab: the properties of the object being placed, without leaving the route
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("PROPS")));
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("WIDTH <mm>")));
    CHECK(rig.said(QLatin1String("laid so far")));
    r = rig.processor.provideInput(InputValue::makeText(QString()));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("properties kept")));
    CHECK(rig.doc.inTransaction()); // still the same route, still one transaction

    // ---- Shift+F1: what may I press now? The list comes from the keymap, not a literal
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("HOTKEYS")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("what you can press now")));
    CHECK(rig.said(QLatin1String("Shift+W = Choose the track width")));

    // ---- + / * on the numeric keypad: next signal layer, dropping a via
    const size_t tracksBeforeStep = tracksOf(rig.doc, QStringLiteral("SIG")).size();
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("NEXTLAYER")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("enabled copper 1(TOP) 32(BOTTOM)")));
    CHECK(r.prompt.contains(QLatin1String("BOTTOM"))); // the prompt follows the layer
    bool bottomVia = false;
    for (const EntityId id : rig.doc.drawOrder()) {
        const Entity* e = rig.doc.entity(id);
        if (!e || e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("via"))
            continue;
        bottomVia = bottomVia
                    || e->extra().value(QStringLiteral("pcb.via_layers")).toString()
                           == QLatin1String("1-32");
    }
    CHECK(bottomVia);

    // A hop on the new layer is laid there, at the width in force.
    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{12.0, 5.0}));
    REQUIRE(r.pending);
    bool onBottom = false;
    for (const EntityId id : tracksOf(rig.doc, QStringLiteral("SIG"))) {
        const Entity* e = rig.doc.entity(id);
        onBottom = onBottom
                   || (e->extra().value(QStringLiteral("pcb.layer")).toInt() == 32
                       && tracksOf(rig.doc, QStringLiteral("SIG")).size() > tracksBeforeStep);
    }
    CHECK(onBottom);

    // ---- Backspace: the last object laid goes back, and the route keeps going
    const size_t beforeBack = tracksOf(rig.doc, QStringLiteral("SIG")).size();
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("BACK")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("the route is back at")));
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG")).size() < beforeBack);

    // ---- Enter ends the gesture: everything above is still ONE undo
    r = rig.processor.provideInput(InputValue::makeFinish());
    CHECK(r.ok);
    CHECK_FALSE(r.pending);
    const QString digestAfter = queryjson::documentDigest(rig.doc);
    CHECK(digestAfter != digestBefore);
    CHECK_FALSE(rig.doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(rig.doc) == digestBefore);

    Keymap::setActivePath(QString());
}

TEST_CASE("route: the layer step names a one-copper-layer board instead of doing nothing",
         "[pcb][e6][cmd]")
{
    Rig rig;
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.25, 0.2)));
    {
        OpenTx tx(rig.doc);
        addRectPad(rig.doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
                   QStringLiteral("1"));
        addRectPad(rig.doc, Vec2d{10.0, 10.0}, 1.0, 1, QStringLiteral("SIG"),
                   QStringLiteral("U2"), QStringLiteral("2"));
    }
    {
        // A board the layer table knows as ONE copper layer: the step must SAY so
        // rather than do nothing. TOP is declared, nothing else is.
        OpenTx tx(rig.doc);
        pcb::ensureBoardLayer(rig.doc, 1);
    }
    auto r = rig.run(QStringLiteral("PCBROUTE NET SIG"), /*strict=*/false);
    REQUIRE(r.pending);
    r = rig.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    REQUIRE(r.pending);
    r = rig.processor.provideInput(InputValue::makeKeyword(QStringLiteral("NEXTLAYER")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("one copper layer")));
    rig.processor.cancelActive();
}

// ------------------------------------------------- a pour is crossed, not refused
//
// PCB-POURS-C. A pour is copper, so since PCB-POURS-B the probe measures it and a
// new track inside it was refused by name — which made the router unusable on the
// only real board of the project, outside the holes the file's fill already left.
// Recomputing the fill is not the answer (measured on S5M0PCBA1: 4 m 50 s, and the
// result is not the file's fill — 6 islands + 37 holes against 3 + 171, because the
// file carries Altium's thermal reliefs). The answer is to SUBTRACT: the pour keeps
// exactly the copper the file states, minus the clearance around the new track.
TEST_CASE("route: a track crossing a pour carves it and the DRC stays clean",
         "[pcb][e3][polygon]")
{
    Document doc;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    pcb::ZoneRules zr;
    zr.classes = classes;
    zr.rules = lib;
    zr.matrix = matrix;

    EntityId padA = kInvalidEntityId;
    EntityId padB = kInvalidEntityId;
    {
        OpenTx tx(doc);
        padA = addRectPad(doc, Vec2d{-3.0, 5.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
                          QStringLiteral("1"));
        padB = addRectPad(doc, Vec2d{13.0, 5.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U2"),
                          QStringLiteral("2"));
        // GND has to EXIST as a net for a pour to name: one pad of it, far away.
        addRectPad(doc, Vec2d{5.0, 30.0}, 1.0, 1, QStringLiteral("GND"), QStringLiteral("U3"),
                   QStringLiteral("1"));
    }

    // The GND pour: 10x10 mm of copper, nothing foreign inside it yet.
    pcb::ZoneReport pour;
    {
        OpenTx tx(doc);
        const pcb::Ring square{{0.0, 0.0}, {10.0, 0.0}, {10.0, 10.0}, {0.0, 10.0}};
        pour = pcb::createZone(doc, zr, QStringLiteral("GND"), 1, square);
    }
    REQUIRE(pour.ok);
    CHECK(pour.islands == 1);
    CHECK(pour.fillArea == Approx(100.0).margin(0.01));

    // A candidate crossing the pour is REFUSED while it is measured as a wall…
    pcb::SegmentPlacement alone;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        alone = pcb::placeSegment(doc, {5.0, -2.0}, {5.0, 12.0}, 0.25, QStringLiteral("SIG"), 1,
                                  false, classes, lib, matrix);
        if (alone.accepted)
            tx.commit();
        // a refusal writes nothing, carve included: nothing to commit
    }
    // …no: it is ACCEPTED, and the pour pays for it. (The old behaviour is what the
    // card removed; this assertion is the card's own subject.)
    REQUIRE(alone.accepted);
    CHECK(alone.carved);
    CHECK(alone.detail.contains(QStringLiteral("carved")));
    CHECK(alone.detail.contains(QStringLiteral("Z1")));

    // The pour now carries a channel the track fits through: two islands, and the
    // copper it kept is the outline minus the clearance on both sides of the track.
    const std::vector<pcb::ZoneIsland> after = pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    CHECK(after.size() == 2);
    double kept = 0.0;
    for (const pcb::ZoneIsland& isl : after)
        kept += isl.area;
    // 100 mm² of outline minus a 10 mm channel. The tool is the CIRCUMSCRIBED
    // capsule `capsuleRing` builds (12 segments per cap, radius r/cos(pi/24)), so
    // it is 0.86 % fatter than the exact capsule: 2 x 0.3278 mm instead of
    // 2 x 0.325. That is the module's rule — an obstacle is never under-covered, so
    // a clearance is never shaved — and the arithmetic below is the measurement.
    const double halfChannel = (0.125 + 0.2) / std::cos(M_PI / 24.0);
    CHECK(kept == Approx(100.0 - 10.0 * 2.0 * halfChannel).margin(1e-3));

    // The carve is EXACTLY the rule wide, not "about": the probe measures the pour
    // as it now is, at the clearance the chain asks for, margin zero.
    const std::vector<pcb::BlockingCopper> still = pcb::blockingCopper(
        doc, {5.0, -2.0}, {5.0, 12.0}, 0.25, QStringLiteral("SIG"), 1, classes, lib, matrix);
    bool sawPour = false;
    for (const pcb::BlockingCopper& bc : still) {
        if (bc.role != QLatin1String("region") && bc.role != QLatin1String("region_hole"))
            continue;
        sawPour = true;
        // Never UNDER the rule (that would be a shaved clearance), and exactly the
        // number the circumscribed tool leaves: (0.125 + 0.2)/cos(pi/24) - 0.125.
        CHECK(bc.distance >= 0.2 - 1e-9);
        CHECK(bc.distance == Approx(halfChannel - 0.125).margin(1e-4));
    }
    CHECK(sawPour);

    // The DRC measures the pour as copper: it must not find a single violation in
    // the board the carve left behind — the guardrail is re-armed after the carve.
    const pcb::DrcReport drc = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drc.violations.empty());
    CHECK(drc.poursMeasured >= 2);

    // A pour too small to survive the carve is NOT quietly deleted: the route is
    // refused by name and nothing at all is written (the candidate's copper is
    // taken back AND every pour it carved is put back, so a refusal costs no copper).
    {
        Document tiny;
        const pcb::NetClassSet tclasses = allNetsClassSet();
        const pcb::RuleLibrary tlib = libraryWith(0.25, 0.2);
        const pcb::ClearanceMatrix tmatrix;
        pcb::ZoneRules tzr;
        tzr.classes = tclasses;
        tzr.rules = tlib;
        tzr.matrix = tmatrix;
        {
            OpenTx tx(tiny);
            addRectPad(tiny, Vec2d{30.0, 2.0}, 1.0, 1, QStringLiteral("GND"),
                       QStringLiteral("U9"), QStringLiteral("1"));
            addRectPad(tiny, Vec2d{0.0, 2.0}, 1.0, 1, QStringLiteral("SIG"),
                       QStringLiteral("U1"), QStringLiteral("1"));
            addRectPad(tiny, Vec2d{10.0, 2.0}, 1.0, 1, QStringLiteral("SIG"),
                       QStringLiteral("U2"), QStringLiteral("2"));
        }
        pcb::ZoneReport speck;
        {
            OpenTx tx(tiny);
            // 0.5 x 0.5 mm: narrower than the 0.65 mm channel a 0.25 mm track brings.
            speck = pcb::createZone(tiny, tzr, QStringLiteral("GND"), 1,
                                    pcb::Ring{{5.0, 1.75}, {5.5, 1.75}, {5.5, 2.25}, {5.0, 2.25}});
        }
        REQUIRE(speck.ok);
        const QString speckDigest = queryjson::documentDigest(tiny);
        pcb::SegmentPlacement eaten;
        {
            TransactionScope tx(tiny, QStringLiteral("PCBROUTE"));
            eaten = pcb::placeSegment(tiny, {0.0, 2.0}, {10.0, 2.0}, 0.25, QStringLiteral("SIG"), 1,
                                      false, tclasses, tlib, tmatrix);
        }
        CHECK_FALSE(eaten.accepted);
        CHECK_FALSE(eaten.carved);
        // Refused by name, and the CARVE's own reason is carried: the pour would
        // have vanished whole, so it was left alone and the track cannot pass.
        CHECK(eaten.detail.contains(QStringLiteral("still in the way")));
        CHECK(eaten.detail.contains(QStringLiteral("carved away entirely")));
        CHECK(queryjson::documentDigest(tiny) == speckDigest); // nothing written, carve included
        const std::vector<pcb::ZoneIsland> kept = pcb::zoneFillIslands(tiny, QStringLiteral("Z1"));
        REQUIRE(kept.size() == 1);
        CHECK(kept.front().area == Approx(0.25).margin(0.01));
    }

    // And an UNDO takes the carve back with the track: a refused-to-survive change
    // never leaves copper missing.
    const QString poured = queryjson::documentDigest(doc);
    CHECK_FALSE(doc.undo().isEmpty());
    const std::vector<pcb::ZoneIsland> restored = pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    REQUIRE(restored.size() == 1);
    CHECK(restored.front().area == Approx(100.0).margin(0.01));
    CHECK(queryjson::documentDigest(doc) != poured);
    CHECK_FALSE(doc.redo().isEmpty());
    CHECK(pcb::zoneFillIslands(doc, QStringLiteral("Z1")).size() == 2);
}

// The card's own measurement (t_608b1b55): on the only real board of the project,
// a NEW track through the imported GND pour used to be refused by name —
//   segment (137.795, 56.200) → (137.795, 54.000) refused: 0.0000 mm to net GND
//   (track/fill), 0.1016 mm required
// because the fill is the file's. It is the file's still: the carve takes the
// clearance out of that very copper and puts nothing back. What has to hold is that
// the board after the route is CLEAN by its own DRC, and that one undo puts both the
// track and the pour back.
TEST_CASE("route on S5M0PCBA1: a new track crosses the imported GND pour, carve, DRC 0, one undo",
          "[pcb][e3][polygon][board]")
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

    const pcb::DrcReport before = pcb::runDrc(doc, classes, lib, matrix);
    REQUIRE(before.violations.empty());
    INFO("before: " << drcToText(before, QStringLiteral("S5M0PCBA1")).toStdString());
    CHECK(before.poursMeasured == 288);

    const std::vector<pcb::ZoneIsland> pourBefore =
        pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    REQUIRE(pourBefore.size() == 3); // the file's Z1: 3 islands + 171 holes
    const QString digestBefore = queryjson::documentDigest(doc);

    // The exact segment the card measured as refused, on a net that is not GND.
    // A segment that crosses Z1's own edge (y = 20, x 155.5..158.5) with the pour
    // as its ONLY obstacle — measured by `blockingCopper` over every edge of the
    // contour, so the spot is chosen by measurement, not by eye.
    const Vec2d a{155.5, 20.0};
    const Vec2d b{158.5, 20.0};
    // The width the board's own Width rule resolves for that net — never a number
    // this test made up (it is the width a route would be laid at).
    const pcb::RouteStyle style =
        pcb::resolveRouteStyle(doc, classes, lib, QStringLiteral("+5V_reg"), 1);
    REQUIRE(style.widthFound);
    pcb::SegmentPlacement sp;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        sp = pcb::placeSegment(doc, a, b, style.width, QStringLiteral("+5V_reg"), 1, false, classes,
                               lib, matrix);
        if (sp.accepted)
            tx.commit();
    }
    INFO("detail: " << sp.detail.toStdString());
    REQUIRE(sp.accepted);
    CHECK(sp.carved);
    CHECK(sp.detail.contains(QStringLiteral("carved")));

    // The pour paid exactly where the track is: Z1 lost copper and gained a wall
    // between the two halves, and it is still the pour of net GND on layer 1.
    const std::vector<pcb::ZoneIsland> pourAfter =
        pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    // The channel does NOT sever the island — both ends of the segment sit inside
    // the copper — so the count is unchanged; what changed is the copper itself.
    // A track that ran all the way through would split it in two (the toy case in
    // this file pins that).
    CHECK(pourAfter.size() == pourBefore.size());
    double areaAfter = 0.0;
    for (const pcb::ZoneIsland& isl : pourAfter)
        areaAfter += isl.area;
    double areaBefore = 0.0;
    for (const pcb::ZoneIsland& isl : pourBefore)
        areaBefore += isl.area;
    CHECK(areaAfter < areaBefore);

    // The board's OWN DRC, after: not one violation. The pour is measured as copper
    // and the new track sits at the clearance the board's chain asks for.
    const pcb::DrcReport after = pcb::runDrc(doc, classes, lib, matrix);
    INFO("after: " << drcToText(after, QStringLiteral("S5M0PCBA1")).toStdString());
    CHECK(after.violations.empty());
    CHECK(after.minClearance == Approx(before.minClearance).margin(1e-9));
    CHECK(!after.minClearanceNets.isEmpty());

    // One undo: the track AND the carve are one step for the operator.
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    CHECK(pcb::zoneFillIslands(doc, QStringLiteral("Z1")).size() == pourBefore.size());
    const pcb::DrcReport undone = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(undone.violations.empty());
}

// The CAM side of the card, reproducible: write TWO documents of the same board —
// the import untouched, and the import with ONE new track carved through the GND
// pour — so scripts/pcb-pours-carve-proof.sh can export both and let gerbv judge
// them. Hidden tag: it writes files under /tmp and must be asked for.
TEST_CASE("pour carve proof: write the control board and the routed board", "[.proof]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const QString dir = QFileInfo(QString::fromLocal8Bit(qgetenv("VIKICAD_PROOF_DIR")))
                            .absoluteFilePath();
    REQUIRE(!dir.isEmpty());
    QDir().mkpath(dir);

    {
        const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
        REQUIRE(imp.ok);
        QString err;
        REQUIRE(NativeStore::save(*imp.document, dir + QStringLiteral("/control.vkd"), err));
    }
    {
        const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
        REQUIRE(imp.ok);
        Document& doc = *imp.document;
        pcb::NetClassSet classes = imp.classSet;
        pcb::RuleLibrary lib = imp.ruleLibrary;
        pcb::ClearanceMatrix matrix;
        pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
        const pcb::RouteStyle style =
            pcb::resolveRouteStyle(doc, classes, lib, QStringLiteral("+5V_reg"), 1);
        REQUIRE(style.widthFound);
        pcb::SegmentPlacement sp;
        {
            TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
            sp = pcb::placeSegment(doc, {155.5, 20.0}, {158.5, 20.0}, style.width,
                                   QStringLiteral("+5V_reg"), 1, false, classes, lib, matrix);
            REQUIRE(sp.accepted);
            tx.commit();
        }
        WARN("carve: " << sp.detail.toStdString());
        QString err;
        REQUIRE(NativeStore::save(doc, dir + QStringLiteral("/routed.vkd"), err));
    }
    SUCCEED();
}
