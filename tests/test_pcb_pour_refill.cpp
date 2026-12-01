#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <cstdio>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "cmd/Input.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Drc.h"
#include "pcb/Inspect.h"
#include "pcb/LayerTable.h"
#include "pcb/Polygon.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

// PCB — ISSUE #17: "a new track inside an imported pour's fill is refused".
//
// PCB-POURS-B made a pour's fill measurable copper, and the routing probe then
// refused a NEW track inside it ("0.0000 mm to net GND (track/fill)"): the fill
// is the file's, so copper inside copper is a short. That is true, and it leaves
// the router unusable on the only real board of the project outside the holes
// the fill already left. The issue named three ways out — re-fill the pour, mark
// it stale, or assume the documented limit — and the first one has a proof
// attached to it: "gerber-ref-diff 32/32, PCBDRC 0, contour unchanged".
//
// THIS FILE IS THAT MEASUREMENT, and it is why the answer is not "re-fill":
// a fill computed here on S5M0PCBA1's TOP pour would MOVE 303,25 mm² of its
// 3 025,69 (10,0 %) and the BOTTOM one 275,92 of 2 974,30 (9,3 %) — so the
// copper the CAM reference agrees with is not what this engine would write. The
// instrument is `pcb::compareFillToFile` (`PCBPOLY CHECK <zone>`), and it writes
// nothing: a refusal that names the pour stays the answer until the arbitration
// is made, because the only other two options both invent state (a fill that is
// not the file's, or a document that can no longer be exported).
//
// What is asserted here, in order of cost:
//   1. the instrument reads ZERO where the fills do agree (a zone this engine
//      owns: a re-fill of it is a no-op, and that is what proves it measures);
//   2. a pour's fill may ENCLOSE another net's copper (FillScope::Pour) while a
//      hand-drawn contour may not — the refusal that made any re-fill impossible;
//   3. a cut-out of an imported pour is filed under the island that CONTAINS it
//      (the .PcbDoc writes its islands, then its cut-outs: the old rule filed all
//      171 of Z1's under its first, 1,6 × 2 mm island);
//   4. the routing refusal names the pour and the measurement, and writes nothing;
//   5. on the reference board, the measured agreement (this one costs ~6 min: the
//      fill is 393 boolean cuts one at a time — see the DEVLOG entry).

using namespace viki;
using Catch::Approx;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

pcb::Ring square(double x0, double y0, double x1, double y1)
{
    return pcb::Ring{{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
}

EntityId addClosedRing(Document& doc, const pcb::Ring& ring, const QString& role, const QString& net,
                       int layer)
{
    std::vector<PolyVertex> verts;
    for (const Vec2d& p : ring)
        verts.push_back(PolyVertex{p, 0.0});
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), true);
    poly->setExtraValue(QStringLiteral("pcb.role"), role);
    poly->setExtraValue(QStringLiteral("pcb.net"), net);
    poly->setExtraValue(QStringLiteral("pcb.layer"), layer);
    return doc.addEntity(std::move(poly));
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

void setClearance(Document& doc, double gapMm)
{
    pcb::DesignRule r;
    r.kind = QStringLiteral("Clearance");
    r.name = QStringLiteral("Clearance");
    r.priority = 1;
    r.netScope = QStringLiteral("DifferentNets");
    r.scope1 = QStringLiteral("All");
    r.scope2 = QStringLiteral("All");
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"),
                                          QStringLiteral("%1mm").arg(gapMm, 0, 'f', 4)));
    pcb::NetClassSet classes;
    pcb::DesignRuleSet rules;
    rules.rules.push_back(r);
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, rules));
}

pcb::ZoneReport makeZone(Document& doc, const pcb::ZoneRules& rules, const QString& net, int layer,
                         const pcb::Ring& contour)
{
    pcb::ZoneReport rep;
    doc.beginTransaction(QStringLiteral("PCBPOLY"));
    rep = pcb::createZone(doc, rules, net, layer, contour);
    if (rep.ok)
        doc.commitTransaction();
    else
        doc.rollbackTransaction();
    return rep;
}

} // namespace

// ------------------------------------------------- 1. the instrument reads zero

TEST_CASE("pcb pour: a zone this engine filled would not move on a re-fill", "[pcb][pour][issue17]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    pcb::ensureBoardLayer(doc, 1);
    // A zone needs a net the document HAS: this stub track is what names GND here.
    addTrack(doc, {20.0, 20.0}, {25.0, 20.0}, 0.3, 1, QStringLiteral("GND"));
    doc.commitTransaction();
    setClearance(doc, 0.2);

    const pcb::ZoneRules rules = pcb::zoneRulesFrom(doc);
    REQUIRE(makeZone(doc, rules, QStringLiteral("GND"), 1, square(0.0, 0.0, 10.0, 10.0)).ok);

    const QString digest = queryjson::documentDigest(doc);
    const pcb::FillAgreement ag = pcb::compareFillToFile(doc, rules, QStringLiteral("Z1"));
    REQUIRE(ag.ok);
    CHECK(ag.fileArea == Approx(100.0).margin(0.02));
    CHECK(ag.computedArea == Approx(100.0).margin(0.02));
    CHECK(ag.xorArea < 0.02); // the same fill, swept twice
    CHECK(ag.xorFraction < 0.001);
    CHECK(ag.fileIslands == 1);
    CHECK(ag.computedIslands == 1);
    CHECK(ag.fileHoles == 0);
    CHECK(ag.fileThermalHoles == 0);
    // The instrument MEASURES: it may not write, not even an undo step.
    CHECK(queryjson::documentDigest(doc) == digest);
}

// ------------------- 2. a pour encloses another net's copper; a contour may not

TEST_CASE("pcb pour: an outline may enclose routed copper — a hand-drawn contour may not",
          "[pcb][pour][issue17]")
{
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    pcb::ensureBoardLayer(doc, 1);
    addTrack(doc, {4.0, 1.0}, {4.0, 9.0}, 0.4, 1, QStringLiteral("SIG"));
    addTrack(doc, {20.0, 20.0}, {25.0, 20.0}, 0.3, 1, QStringLiteral("GND"));
    doc.commitTransaction();
    setClearance(doc, 0.2);

    const pcb::ZoneRules rules = pcb::zoneRulesFrom(doc);
    const pcb::Ring outline = square(0.0, 0.0, 10.0, 10.0);

    // A zone drawn over the track: refused BY NAME, nothing written.
    const pcb::FillResult asZone = pcb::computeFill(doc, rules, QStringLiteral("GND"), 1, outline);
    CHECK_FALSE(asZone.ok);
    CHECK(asZone.error.contains(QStringLiteral("the contour covers")));

    // A pour: the same outline, and the track is what the fill gives way to.
    const pcb::FillResult asPour =
        pcb::computeFill(doc, rules, QStringLiteral("GND"), 1, outline, pcb::FillScope::Pour);
    REQUIRE(asPour.ok);
    CHECK(asPour.area < 100.0);
    CHECK(asPour.area > 90.0);
    CHECK(asPour.islands.size() == 1);
    CHECK(asPour.islands.front().holes.size() == 1); // the track's channel
    // Said, not silent: what was enclosed is counted in the notes.
    const QString notes = asPour.notes.join(QLatin1Char(' '));
    CHECK(notes.contains(QStringLiteral("encloses 1 copper object")));
    // The fill's area is its rings' arithmetic — the outline minus the channel,
    // counted ONCE (a cut-out subtracted twice reported 86,08 mm² for this very
    // shape before the fix in this card).
    CHECK(asPour.area > 90.0);
    CHECK(asPour.area < 94.0);
}

// ------------- 3. a cut-out belongs to the island that contains it (issue #17)

TEST_CASE("pcb pour: an imported pour's cut-out is filed under the island that contains it",
          "[pcb][pour][issue17]")
{
    // The .PcbDoc's own layout, reproduced: island, island, THEN the cut-out that
    // belongs to the second one. The old rule ("the first region of the same net
    // before it") filed it under the first, so the material it belongs to read as
    // SOLID — and any fill that had to give way to that material was cut where the
    // file says there is no copper. Z1 of S5M0PCBA1 is exactly this shape: three
    // islands (23, 47, 577 vertices) then 171 cut-outs.
    Document doc;
    doc.beginTransaction(QStringLiteral("board"));
    pcb::ensureBoardLayer(doc, 1);
    addClosedRing(doc, square(0.0, 0.0, 5.0, 5.0), QStringLiteral("region"), QStringLiteral("GND"), 1);
    // A ring of copper 10..20 with nothing between 13 and 17.
    addClosedRing(doc, square(10.0, 10.0, 20.0, 20.0), QStringLiteral("region"), QStringLiteral("GND"), 1);
    addClosedRing(doc, square(13.0, 13.0, 17.0, 17.0), QStringLiteral("region_hole"),
                  QStringLiteral("GND"), 1);
    addTrack(doc, {30.0, 30.0}, {35.0, 30.0}, 0.3, 1, QStringLiteral("VCC"));
    doc.commitTransaction();
    setClearance(doc, 0.2);

    const pcb::ZoneRules rules = pcb::zoneRulesFrom(doc);
    // A zone inside the cut-out: no copper of GND there, so it is legal, and its
    // fill is the whole 2 × 2 mm square.
    const pcb::ZoneReport rep = makeZone(doc, rules, QStringLiteral("VCC"), 1, square(14.0, 14.0, 16.0, 16.0));
    INFO("zone refused: " << rep.error.toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.fillArea == Approx(4.0).margin(0.01));
    CHECK(rep.islands == 1);
    CHECK(rep.holes == 0); // the new fill has no cut-out of its own
}

// ---------------------------------- 4. the refusal names the pour, writes nothing

TEST_CASE("pcb pour: a new track inside an imported pour is refused by name with the measurement",
          "[pcb][pour][issue17][ref]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc absent (the reference kits live outside the repository)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document doc = std::move(*imp.document);

    const QString digest = queryjson::documentDigest(doc);
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
    REQUIRE(lib.ruleCount() > 0);

    pcb::RouteRequest req;
    req.net = QStringLiteral("NetD10_1");
    req.layer = 1;
    req.conflict = pcb::ConflictMode::Stop;
    req.points = {{Vec2d{137.795, 56.2}, 0}, {Vec2d{137.795, 54.0}, 0}};
    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        tx.rollback();
    }

    CHECK_FALSE(rep.ok);
    CHECK(rep.segments == 0);
    CHECK(rep.refused == 1);
    const QString all = rep.messages.join(QLatin1Char('\n'));
    // The two numbers the issue quotes: it is a short, and it is named.
    CHECK(all.contains(QStringLiteral("0.0000 mm")));
    CHECK(all.contains(QStringLiteral("GND")));
    CHECK(all.contains(QStringLiteral("track/fill")));
    CHECK_FALSE(all.contains(QStringLiteral("re-pour the zone")));
    CHECK(queryjson::documentDigest(doc) == digest);

    // The NEGOTIATING path names the pour itself: a shove is impossible (there is
    // no track to push, the copper is the fill), and the refusal says what to do
    // instead of promising a re-pour that this engine cannot make the file's.
    pcb::RouteRequest shove = req;
    shove.conflict = pcb::ConflictMode::PushShove;
    pcb::RouteReport rep2;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        rep2 = pcb::traceRoute(doc, shove, classes, lib, matrix);
        tx.rollback();
    }
    const QString all2 = rep2.messages.join(QLatin1Char('\n'));
    CHECK_FALSE(rep2.ok);
    CHECK(rep2.segments == 0);
    CHECK(all2.contains(QStringLiteral("COPPER POUR")));
    CHECK(all2.contains(QStringLiteral("Z1"))); // the pour, by name
    CHECK(all2.contains(QStringLiteral("PCBPOLY CHECK Z1")));
    CHECK_FALSE(all2.contains(QStringLiteral("re-pour the zone")));
    CHECK(queryjson::documentDigest(doc) == digest);
}

// ------------------------------- 5. the measurement on the reference board (~6 min)

TEST_CASE("pcb pour: re-filling the reference board's pours is measured — and it is not free",
          "[pcb][pour][issue17][ref]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc absent (the reference kits live outside the repository)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document doc = std::move(*imp.document);

    bool hasModel = false;
    const pcb::ZoneRules rules = pcb::zoneRulesFrom(doc, &hasModel);
    REQUIRE(hasModel);
    const QString digest = queryjson::documentDigest(doc);

    // Z1 — TOP, 3 islands, 171 cut-outs. The numbers below are the measurement of
    // 2026-11-30 on this board; they are pinned, not approximated, because they are
    // the argument: a re-fill puts copper where the CAM reference has none.
    const pcb::FillAgreement top = pcb::compareFillToFile(doc, rules, QStringLiteral("Z1"));
    std::printf("\n[Z1] file %.2f mm² (%d islands, %d holes, %d around a pad) · computed %.2f mm² "
                "(%d islands, %d holes) · %0.2f mm² would move (%.1f %%)\n",
                top.fileArea, top.fileIslands, top.fileHoles, top.fileThermalHoles, top.computedArea,
                top.computedIslands, top.computedHoles, top.xorArea, 100.0 * top.xorFraction);
    REQUIRE(top.ok);
    CHECK(top.fileIslands == 3);
    CHECK(top.fileHoles == 171);
    CHECK(top.computedHoles != top.fileHoles);
    // The re-fill keeps MORE copper than the file: 393 objects of other nets, each
    // subtracted at the Clearance rule's 4 mil, where the file pulled back further.
    CHECK(top.computedArea > top.fileArea + 100.0);
    CHECK(top.xorArea > 200.0);            // 303,25 mm² measured
    CHECK(top.xorFraction > 0.05);         // 10,0 % measured — a tenth of the pour
    CHECK(top.xorFraction < 0.20);

    const pcb::FillAgreement bottom = pcb::compareFillToFile(doc, rules, QStringLiteral("Z2"));
    std::printf("[Z2] file %.2f mm² (%d islands, %d holes) · computed %.2f mm² (%d islands, %d "
                "holes) · %0.2f mm² would move (%.1f %%)\n",
                bottom.fileArea, bottom.fileIslands, bottom.fileHoles, bottom.computedArea,
                bottom.computedIslands, bottom.computedHoles, bottom.xorArea,
                100.0 * bottom.xorFraction);
    REQUIRE(bottom.ok);
    CHECK(bottom.fileIslands == 11);
    CHECK(bottom.fileHoles == 103);
    CHECK(bottom.xorArea > 150.0); // 275,92 mm² measured
    CHECK(bottom.xorFraction > 0.05);

    // THE POINT OF THE CARD: nothing was written, and the document still holds the
    // copper the file states.
    CHECK(queryjson::documentDigest(doc) == digest);
    CHECK(pcb::zoneIsImported(doc, QStringLiteral("Z1")));
    CHECK(pcb::zoneIsImported(doc, QStringLiteral("Z2")));
}
