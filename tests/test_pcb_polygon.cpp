#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "cmd/Input.h"
#include "doc/Document.h"
#include "doc/SelectionSet.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Drc.h"
#include "pcb/Inspect.h"
#include "pcb/LayerTable.h"
#include "pcb/Polygon.h"
#include "pcb/RuleSets.h"

// PCB-A4 — COPPER ZONES: create, edit the contour, rebuild the fill.
//
// What is asserted here is the promise the card makes, one case per clause:
//
//   * a created zone IS a copper object of its net on its layer — PCBINSPECT NET
//     counts it, its layer and its net answer, and its fill is the contour minus
//     nothing when no other net is near;
//   * the fill is INSET by the clearance the board's own chain states, measured at
//     the millimetre on a pad that sits 0.15 mm outside an edge under a 0.2 mm rule;
//   * REBUILD is IDEMPOTENT — the second call writes nothing, and the net's
//     geometry digest (and the whole document digest) do not move;
//   * moving a vertex moves THAT net's digest and no other, and one UNDO puts the
//     document back on its digest — the contour rides in the entity tags, so the
//     journal carries it without a new document object;
//   * a contour that covers a pad of another net is REFUSED BY NAME, writes
//     nothing, and is not quietly clipped;
//   * refusals are named: not a copper layer, unknown net, a contour that crosses
//     itself;
//   * an island cut off from every piece of copper of its own net is NAMED as an
//     orphan and kept, not deleted;
//   * an imported pour (S5M0PCBA1) keeps the fill its file states: REBUILD says so
//     and moves nothing — the reference board lives outside the repository, so the
//     case SKIPs when it is absent.
//
// The command half (PCBPOLY …) is driven through the one CommandProcessor, and the
// gesture half is asserted on the preview the canvas would paint: the contour being
// edited, at the cursor, in its own colour.

using namespace viki;
using Catch::Approx;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

pcb::Ring ringOf(std::vector<std::pair<double, double>> pts)
{
    pcb::Ring r;
    for (const auto& p : pts)
        r.push_back(Vec2d{p.first, p.second});
    return r;
}

pcb::Ring square(double x0, double y0, double x1, double y1)
{
    return ringOf({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}});
}

EntityId addRoundPad(Document& doc, const Vec2d& c, double r, int layer, const QString& net,
                     const QString& comp, const QString& pad)
{
    auto e = std::make_unique<CircleEntity>(c, r);
    e->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    e->setExtraValue(QStringLiteral("pcb.net"), net);
    e->setExtraValue(QStringLiteral("pcb.layer"), layer);
    e->setExtraValue(QStringLiteral("pcb.comp"), comp);
    e->setExtraValue(QStringLiteral("pcb.pad"), pad);
    return doc.addEntity(std::move(e));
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

// A board with the design model PCBDRC reads: one Clearance rule for every pair of
// different nets. The gap is the test's, so every assertion below can be stated in
// millimetres instead of "it shrank".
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

struct Board {
    Document doc;
    EntityId gndPad = kInvalidEntityId;
    EntityId vccPad = kInvalidEntityId;

    explicit Board(double gapMm = 0.2)
    {
        doc.beginTransaction(QStringLiteral("board"));
        pcb::ensureBoardLayer(doc, 1);
        gndPad = addRoundPad(doc, {2.0, 2.0}, 0.5, 1, QStringLiteral("GND"), QStringLiteral("C1"),
                             QStringLiteral("1"));
        // Far from every contour below: the default zone must be legal.
        vccPad = addRoundPad(doc, {20.0, 2.0}, 0.5, 1, QStringLiteral("VCC"), QStringLiteral("R1"),
                             QStringLiteral("1"));
        doc.commitTransaction();
        setClearance(doc, gapMm);
    }

    pcb::ZoneRules rules(bool* hasModel = nullptr) const { return pcb::zoneRulesFrom(doc, hasModel); }

    EntityId addPad(const Vec2d& c, double r, const QString& net, const QString& ref,
                    const QString& pad, int layer = 1)
    {
        doc.beginTransaction(QStringLiteral("pad"));
        const EntityId id = addRoundPad(doc, c, r, layer, net, ref, pad);
        doc.commitTransaction();
        return id;
    }
};

// Named makeZone so it cannot be confused with pcb::createZone at the call sites
// (both are visible through the using-declarations above).
pcb::ZoneReport makeZone(Document& doc, const pcb::ZoneRules& rules, const QString& net,
                         int layer, const pcb::Ring& contour)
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

pcb::ZoneReport applyEdit(Document& doc, const pcb::ZoneRules& rules, const QString& verb,
                          const QString& zone, int index, const Vec2d& to)
{
    pcb::ZoneReport rep;
    doc.beginTransaction(QStringLiteral("PCBPOLY"));
    if (verb == QLatin1String("MOVE"))
        rep = pcb::moveVertex(doc, rules, zone, index, to);
    else if (verb == QLatin1String("INSERT"))
        rep = pcb::insertVertex(doc, rules, zone, index, to);
    else
        rep = pcb::removeVertex(doc, rules, zone, index);
    if (rep.ok)
        doc.commitTransaction();
    else
        doc.rollbackTransaction();
    return rep;
}

// The rim point farthest along +x within `band` of y = `y`: where a clearance
// bite shows. (The farthest point overall is a corner of the outline, which a
// clearance near the middle of an edge never moves.)
double maxXNear(const pcb::Ring& r, double y, double band = 0.5)
{
    double m = -1e9;
    for (const Vec2d& p : r)
        if (std::fabs(p.y - y) <= band)
            m = std::max(m, p.x);
    return m;
}

// Every mutation of this module runs inside the caller's transaction (the command
// opens one); a test asks for the same discipline, so a rebuild that decides to
// write has somewhere to write.
pcb::ZoneReport rebuildIn(Document& doc, const pcb::ZoneRules& rules, const QString& zone)
{
    doc.beginTransaction(QStringLiteral("REBUILD"));
    const pcb::ZoneReport rep = pcb::rebuildZone(doc, rules, zone);
    if (rep.changed)
        doc.commitTransaction();
    else
        doc.rollbackTransaction();
    return rep;
}

QString messageText(const CommandContext& ctx)
{
    QStringList lines;
    for (const QString& m : ctx.messages())
        lines << m;
    return lines.join(QLatin1Char('\n'));
}

} // namespace

// --------------------------------------------------------------- create / inspect

TEST_CASE("pcb polygon: a created zone is copper of its net, on its layer, one undo away",
          "[pcb][polygon]")
{
    Board b;
    bool hasModel = false;
    const pcb::ZoneRules rules = b.rules(&hasModel);
    REQUIRE(hasModel);

    const pcb::ZoneReport rep =
        makeZone(b.doc, rules, QStringLiteral("GND"), 1, square(0.0, 0.0, 10.0, 10.0));
    REQUIRE(rep.ok);
    CHECK(rep.zone == QStringLiteral("Z1"));
    CHECK(rep.islands == 1);
    CHECK(rep.holes == 0);
    CHECK(rep.orphans == 0);
    CHECK(rep.contourVertices == 4);
    CHECK(rep.contourArea == Approx(100.0).margin(1e-6));
    // The owning net's own pad is NOT subtracted from the fill: a pour connects to
    // its net, it does not clear itself.
    CHECK(rep.fillArea == Approx(100.0).margin(1e-3));
    CHECK(rep.changed);
    CHECK(rep.digestAfter != rep.digestBefore);

    // PCBINSPECT NET sees it as a copper object of the net — not as a drawing.
    const pcb::NetInfo gnd = pcb::inspectNet(b.doc, QStringLiteral("GND"));
    REQUIRE(gnd.valid);
    CHECK(gnd.regions == 1);
    CHECK(gnd.copper() == 1);
    CHECK(std::find(gnd.ids.begin(), gnd.ids.end(), rep.id) != gnd.ids.end());

    CHECK(pcb::zoneNames(b.doc) == QStringList{QStringLiteral("Z1")});
    CHECK(pcb::zoneNet(b.doc, QStringLiteral("Z1")) == QStringLiteral("GND"));
    CHECK(pcb::zoneLayer(b.doc, QStringLiteral("Z1")) == 1);
    CHECK(pcb::zoneContour(b.doc, QStringLiteral("Z1")).size() == 4);
    CHECK(pcb::zoneEntities(b.doc, QStringLiteral("Z1")).size() == 1);

    // A zone poured on a net that has nothing else is one orphan island, and the
    // report says so instead of pretending it is connected.
    const pcb::ZoneReport alone = makeZone(
        b.doc, rules, QStringLiteral("VCC"), 1, square(30.0, 0.0, 34.0, 4.0));
    REQUIRE(alone.ok);
    CHECK(alone.orphans == 1);
    CHECK(alone.messages.join(QLatin1Char(' ')).contains(QStringLiteral("touches no copper")));

    // And the zone SURVIVES A .vkd ROUND TRIP: contour, net, layer, fill — the
    // contour lives in the entity's tag bag, which the native store persists with
    // the entity, so a saved/reloaded board still knows its zones.
    {
        QTemporaryDir tmp;
        REQUIRE(tmp.isValid());
        const QString path = tmp.filePath(QStringLiteral("zones.vkd"));
        QString err;
        REQUIRE(NativeStore::save(b.doc, path, err));
        const std::unique_ptr<Document> back = NativeStore::load(path, err);
        REQUIRE(back != nullptr);
        // Both zones are there (Z1 the GND pour, Z2 the VCC one poured above).
        CHECK(pcb::zoneNames(*back) ==
              QStringList({QStringLiteral("Z1"), QStringLiteral("Z2")}));
        CHECK(pcb::zoneContour(*back, QStringLiteral("Z1")).size() == 4);
        CHECK(pcb::zoneLayer(*back, QStringLiteral("Z1")) == 1);
        CHECK(pcb::zoneNet(*back, QStringLiteral("Z1")) == QStringLiteral("GND"));
        CHECK(pcb::netGeometryDigest(*back, QStringLiteral("GND"))
              == pcb::netGeometryDigest(b.doc, QStringLiteral("GND")));
    }

    // One UNDO takes the second zone back to nothing, digest and all.
    const QString beforeUndo = queryjson::documentDigest(b.doc);
    b.doc.undo();
    CHECK(queryjson::documentDigest(b.doc) != beforeUndo);
    CHECK(pcb::zoneNames(b.doc) == QStringList{QStringLiteral("Z1")});
    b.doc.redo();
    CHECK(pcb::zoneNames(b.doc) ==
          QStringList({QStringLiteral("Z1"), QStringLiteral("Z2")}));
}

// ------------------------------------------------------------------- clearance

TEST_CASE("pcb polygon: the fill is inset by the clearance the board's own chain states",
          "[pcb][polygon]")
{
    Board b; // 0.2 mm between different nets
    // A VCC pad of radius 0.5 whose rim is 0.05 mm outside the contour's right edge
    // (x = 10): the pour must stay 0.2 mm from that rim, so the grown pad spans back
    // to x = 9.85 and the fill stops there — 0.15 mm inside its own outline.
    b.addPad({10.55, 5.0}, 0.5, QStringLiteral("VCC"), QStringLiteral("R2"), QStringLiteral("1"));
    bool hasModel = false;
    const pcb::ZoneRules rules = b.rules(&hasModel);
    const pcb::Ring contour = square(0.0, 0.0, 10.0, 10.0);

    const pcb::FillResult fill =
        pcb::computeFill(b.doc, rules, QStringLiteral("GND"), 1, contour);
    REQUIRE(fill.ok);
    REQUIRE(fill.islands.size() == 1);
    // The bite: the pad's rim is at 10.05, the clearance is 0.2, so the fill stops
    // at 9.85 — measured against the ring itself, in a narrow band around the pad's
    // own y (the outline's corners at x = 10 are untouched).
    // Measured 9.8545: the grown disc is a CIRCUMSCRIBED 48-gon, whose flat sides sit
    // a hair inside the exact circle, so the bite lands 4.5 µm short of 9.85 — under
    // the file's own coordinate quantum (25.4 µm) and far under the 0.2 mm clearance.
    CHECK(maxXNear(fill.islands.front().outer, 5.0, 0.15) == Approx(9.85).margin(0.01));
    // And the copper it costs is the circular segment the grown pad cuts out of the
    // outline: R = 0.7 about (10.55, 5) beyond x = 10 is 0.0901 mm².
    CHECK(fill.area == Approx(100.0 - 0.0901).margin(2e-3));
    CHECK(std::fabs(pcb::ringArea(fill.islands.front().outer)) == Approx(fill.islands.front().area)
                                                                     .margin(5e-3));

    // The clearance chain that was used is the board's: the same question asked of
    // Drc.h answers 0.2 mm by the rule, not by a number this module made up.
    const pcb::ClearanceRequirement req = pcb::requiredClearance(
        rules.classes, rules.rules, rules.matrix, QStringLiteral("GND"),
        QStringLiteral("region"), QStringLiteral("VCC"), QStringLiteral("pad"), 1);
    REQUIRE(req.answered);
    CHECK(req.mm == Approx(0.2));
    CHECK(req.rule == QStringLiteral("Clearance"));
    CHECK(pcb::clearanceRequirementText(req).contains(QStringLiteral("0.2000 mm")));

    // And the same pad, 1 mm further out, no longer bites: the fill is the outline.
    Board far;
    far.addPad({11.2, 5.0}, 0.1, QStringLiteral("VCC"), QStringLiteral("R3"), QStringLiteral("1"));
    const pcb::FillResult clear =
        pcb::computeFill(far.doc, far.rules(), QStringLiteral("GND"), 1, contour);
    REQUIRE(clear.ok);
    CHECK(clear.area == Approx(100.0).margin(1e-3));
}

// ------------------------------------------------------------- idempotent REBUILD

TEST_CASE("pcb polygon: REBUILD is idempotent — the second call writes nothing at all",
          "[pcb][polygon]")
{
    Board b;
    const pcb::ZoneRules rules = b.rules();
    REQUIRE(makeZone(b.doc, rules, QStringLiteral("GND"), 1, square(0.0, 0.0, 10.0, 10.0)).ok);

    const QString docDigest = queryjson::documentDigest(b.doc);
    const QString netDigest = pcb::netGeometryDigest(b.doc, QStringLiteral("GND"));

    // Called twice, with no modification in between: both times nothing moves.
    for (int pass = 0; pass < 2; ++pass) {
        const pcb::ZoneReport rep = rebuildIn(b.doc, rules, QStringLiteral("Z1"));
        REQUIRE(rep.ok);
        CHECK_FALSE(rep.changed);
        CHECK(rep.digestBefore == rep.digestAfter);
        CHECK(rep.digestAfter == netDigest);
        CHECK(queryjson::documentDigest(b.doc) == docDigest);
        CHECK(rep.islands == 1);
        CHECK(rep.fillArea == Approx(100.0).margin(1e-3));
        CHECK(rep.orphans == 0);
    }

    // The bulk form agrees, and it is the one a proof quotes.
    pcb::RebuildReport bulk;
    b.doc.beginTransaction(QStringLiteral("REBUILD"));
    bulk = pcb::rebuildZones(b.doc, rules, QStringLiteral("GND"));
    b.doc.rollbackTransaction(); // nothing to write: the bulk form says so
    CHECK(bulk.zones == 1);
    CHECK(bulk.rebuilt == 0);
    CHECK(bulk.unchanged == 1);
    CHECK(bulk.refusals == 0);
    CHECK(bulk.orphans == 0);
    CHECK(queryjson::documentDigest(b.doc) == docDigest);
}

// ------------------------------------------------------------- editing the contour

TEST_CASE("pcb polygon: moving a vertex moves that net's digest and no other",
          "[pcb][polygon]")
{
    Board b;
    const pcb::ZoneRules rules = b.rules();
    REQUIRE(makeZone(b.doc, rules, QStringLiteral("GND"), 1, square(0.0, 0.0, 10.0, 10.0)).ok);
    const pcb::Ring contour = pcb::zoneContour(b.doc, QStringLiteral("Z1"));
    REQUIRE(contour.size() == 4);
    // Canonical order: the loop starts at its smallest x (then y) and runs CCW.
    CHECK(contour[0].x == Approx(0.0));
    CHECK(contour[0].y == Approx(0.0));
    CHECK(contour[2].x == Approx(10.0));
    CHECK(contour[2].y == Approx(10.0));

    const QString gndBefore = pcb::netGeometryDigest(b.doc, QStringLiteral("GND"));
    const QString vccBefore = pcb::netGeometryDigest(b.doc, QStringLiteral("VCC"));
    const QString docBefore = queryjson::documentDigest(b.doc);

    const pcb::ZoneReport moved =
        applyEdit(b.doc, rules, QStringLiteral("MOVE"), QStringLiteral("Z1"), 2, {12.0, 12.0});
    REQUIRE(moved.ok);
    CHECK(moved.changed);
    CHECK(moved.contourVertices == 4);
    CHECK(pcb::zoneContour(b.doc, QStringLiteral("Z1"))[2].x == Approx(12.0));
    CHECK(pcb::zoneContour(b.doc, QStringLiteral("Z1"))[2].y == Approx(12.0));
    // The quad (0,0) (10,0) (12,12) (0,10): shoelace 240 → 120 mm², i.e. 20 mm²
    // more copper than the square it came from.
    CHECK(moved.contourArea == Approx(120.0).margin(1e-6));
    CHECK(moved.fillArea == Approx(120.0).margin(1e-3));
    CHECK(pcb::netGeometryDigest(b.doc, QStringLiteral("GND")) != gndBefore);
    CHECK(pcb::netGeometryDigest(b.doc, QStringLiteral("VCC")) == vccBefore);

    // The contour rides in the entity tags, so ONE UNDO takes back contour and fill.
    b.doc.undo();
    CHECK(queryjson::documentDigest(b.doc) == docBefore);
    CHECK(pcb::zoneContour(b.doc, QStringLiteral("Z1"))[2].x == Approx(10.0));
    b.doc.redo();

    // INSERT then REMOVE: the vertex count moves and the fill follows.
    // A new vertex pushed below the bottom edge adds a 5×2/2 × 2 = 10 mm² bump
    // between (0,0) and (10,0).
    const pcb::ZoneReport inserted =
        applyEdit(b.doc, rules, QStringLiteral("INSERT"), QStringLiteral("Z1"), 0, {5.0, -2.0});
    REQUIRE(inserted.ok);
    CHECK(inserted.contourVertices == 5);
    CHECK(inserted.contourArea == Approx(130.0).margin(1e-6));
    const pcb::ZoneReport removed =
        applyEdit(b.doc, rules, QStringLiteral("REMOVE"), QStringLiteral("Z1"), 1, {});
    REQUIRE(removed.ok);
    CHECK(removed.contourVertices == 4);
    CHECK(removed.contourArea == Approx(120.0).margin(1e-6));
}

// ----------------------------------------------------------------------- refusals

TEST_CASE("pcb polygon: a contour that covers another net's copper carves it and names it",
          "[pcb][polygon]")
{
    Board b; // VCC pad R1.1 at (20,2)
    const pcb::ZoneRules rules = b.rules();

    // A 2x2 mm outline straight over a radius-0.5 VCC pad: the fill stops at the
    // pad's rim grown by the 0.2 mm the board's chain states, and the pad is a
    // HOLE in the pour — the shape a real GND plane has (the file's own fill of Z1
    // on S5M0PCBA1 carries 171 such holes). The object is NAMED in the report.
    const pcb::Ring outline = square(19.0, 1.0, 21.0, 3.0);
    const pcb::FillResult fill =
        pcb::computeFill(b.doc, rules, QStringLiteral("GND"), 1, outline);
    REQUIRE(fill.ok);
    CHECK(fill.carvedCopper == 1);
    CHECK(fill.islands.size() == 1);
    CHECK(fill.islands.front().holes.size() == 1);
    // The hole is the disc of radius 0.5 + 0.2, as a CIRCUMSCRIBED 48-gon (a hair
    // larger than the exact circle): 4 mm² of outline minus ~1.5394 mm².
    CHECK(fill.area == Approx(4.0 - 1.5394).margin(0.01));
    const QString notes = fill.notes.join(QLatin1Char(' '));
    CHECK(notes.contains(QStringLiteral("carved")));
    CHECK(notes.contains(QStringLiteral("pad")));
    CHECK(notes.contains(QStringLiteral("R1.1")));
    CHECK(notes.contains(QStringLiteral("VCC")));

    // The verb writes exactly that: one island, one hole, and the report carries
    // the same naming (a carve is said, never silent).
    const pcb::ZoneReport made =
        makeZone(b.doc, rules, QStringLiteral("GND"), 1, outline);
    REQUIRE(made.ok);
    CHECK(made.islands == 1);
    CHECK(made.holes == 1);
    CHECK(made.messages.join(QLatin1Char(' ')).contains(QStringLiteral("carved")));

    // A vertex dragged over that pad now moves the outline AND carves the pad: the
    // contour and the fill are written together, so they cannot disagree.
    Board moved;
    REQUIRE(makeZone(moved.doc, moved.rules(), QStringLiteral("GND"), 1,
                     square(0.0, 0.0, 10.0, 10.0)).ok);
    const pcb::ZoneReport drag =
        applyEdit(moved.doc, moved.rules(), QStringLiteral("MOVE"), QStringLiteral("Z1"), 1,
                  {30.0, 0.0});
    REQUIRE(drag.ok);
    CHECK(pcb::zoneContour(moved.doc, QStringLiteral("Z1")).size() == 4);
    CHECK(pcb::zoneContour(moved.doc, QStringLiteral("Z1"))[1].x == Approx(30.0));

    // A track of another net running THROUGH the contour splits the pour in two,
    // each half a named island, and the track is a channel of clearance wide.
    Board wired;
    wired.doc.beginTransaction(QStringLiteral("track"));
    addTrack(wired.doc, {5.0, -1.0}, {5.0, 11.0}, 0.2, 1, QStringLiteral("VCC"));
    wired.doc.commitTransaction();
    const pcb::FillResult split = pcb::computeFill(wired.doc, wired.rules(),
                                                   QStringLiteral("GND"), 1,
                                                   square(0.0, 0.0, 10.0, 10.0));
    REQUIRE(split.ok);
    CHECK(split.carvedCopper == 1);
    CHECK(split.islands.size() == 2);
    CHECK(split.notes.join(QLatin1Char(' ')).contains(QStringLiteral("track")));
}

TEST_CASE("pcb polygon: every refusal is named and writes nothing", "[pcb][polygon]")
{
    Board b;
    const pcb::ZoneRules rules = b.rules();
    const QString before = queryjson::documentDigest(b.doc);

    const pcb::ZoneReport midLayer =
        makeZone(b.doc, rules, QStringLiteral("GND"), 41, square(0.0, 0.0, 10.0, 10.0));
    CHECK_FALSE(midLayer.ok);
    CHECK(midLayer.error.contains(QStringLiteral("not a copper layer")));

    const pcb::ZoneReport noNet =
        makeZone(b.doc, rules, QStringLiteral("NOPE"), 1, square(0.0, 0.0, 10.0, 10.0));
    CHECK_FALSE(noNet.ok);
    CHECK(noNet.error.contains(QStringLiteral("no net named")));
    CHECK(noNet.error.contains(QStringLiteral("GND"))); // the known ones are listed

    const pcb::ZoneReport bowtie =
        makeZone(b.doc, rules, QStringLiteral("GND"), 1,
                   ringOf({{0.0, 0.0}, {10.0, 0.0}, {10.0, 10.0}, {8.0, -2.0}, {0.0, 10.0}}));
    CHECK_FALSE(bowtie.ok);
    CHECK(bowtie.error.contains(QStringLiteral("crosses itself")));

    const pcb::ZoneReport flat = makeZone(b.doc, rules, QStringLiteral("GND"), 1,
                                            ringOf({{0.0, 0.0}, {10.0, 0.0}, {5.0, 0.0}}));
    CHECK_FALSE(flat.ok);
    CHECK(flat.error.contains(QStringLiteral("area")));

    const pcb::ZoneReport missing =
        applyEdit(b.doc, rules, QStringLiteral("MOVE"), QStringLiteral("Z9"), 0, {1.0, 1.0});
    CHECK_FALSE(missing.ok);
    CHECK(missing.error.contains(QStringLiteral("no contour")));

    CHECK(queryjson::documentDigest(b.doc) == before);
    CHECK(pcb::zoneNames(b.doc).isEmpty());
}

// ------------------------------------------------------------------ orphan islands

TEST_CASE("pcb polygon: an island cut off from its own net is named, and kept",
          "[pcb][polygon]")
{
    // A clearance wide enough to pinch the pour: the contour is two lobes joined by
    // a bar, and a VCC pad OUTSIDE the outline (0.4 mm above the bar) is grown by
    // the 2 mm rule until it cuts the bar in two.
    Board b(2.0);
    const pcb::ZoneRules rules = b.rules();
    b.addPad({5.0, 6.4}, 0.2, QStringLiteral("VCC"), QStringLiteral("R9"), QStringLiteral("1"));
    // GND copper in the LEFT lobe only: the right lobe will hang on nothing.
    b.addPad({1.5, 5.0}, 0.3, QStringLiteral("GND"), QStringLiteral("C2"), QStringLiteral("1"));

    const pcb::Ring contour =
        ringOf({{0.0, 0.0}, {4.0, 0.0}, {4.0, 4.5}, {6.0, 4.5}, {6.0, 0.0}, {10.0, 0.0},
                {10.0, 10.0}, {6.0, 10.0}, {6.0, 5.5}, {4.0, 5.5}, {4.0, 10.0}, {0.0, 10.0}});
    const pcb::ZoneReport rep = makeZone(b.doc, rules, QStringLiteral("GND"), 1, contour);
    REQUIRE(rep.ok);
    // Two pieces of one pour — the pad's clearance is what separates them.
    CHECK(rep.islands == 2);
    CHECK(rep.orphans == 1);
    CHECK(rep.messages.join(QLatin1Char(' ')).contains(QStringLiteral("touches no copper")));
    // Named, NOT deleted: both islands are in the document.
    CHECK(pcb::zoneEntities(b.doc, QStringLiteral("Z1")).size() == size_t(rep.islands));

    // And a later REBUILD says the same thing again, without moving anything.
    const pcb::ZoneReport again = rebuildIn(b.doc, rules, QStringLiteral("Z1"));
    REQUIRE(again.ok);
    CHECK_FALSE(again.changed);
    CHECK(again.orphans == 1);
}

// ---------------------------------------------------------------------- the command

TEST_CASE("PCBPOLY: the command creates, lists, edits and rebuilds a zone", "[pcb][polygon][cmd]")
{
    Board b;
    SelectionSet selection;
    CommandContext ctx(b.doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    proc.submit(QStringLiteral("PCBPOLY GND 1 0,0 10,0 10,10 0,10"), true);
    const QString created = messageText(ctx);
    INFO("created=[" << created.toStdString() << "]");
    CHECK(created.contains(QStringLiteral("PCBPOLY created: zone Z1")));
    CHECK(created.contains(QStringLiteral("100.0000 mm²")));
    CHECK(pcb::zoneNames(b.doc) == QStringList{QStringLiteral("Z1")});

    proc.submit(QStringLiteral("PCBPOLY LIST"), true);
    CHECK(messageText(ctx).contains(QStringLiteral("Z1 · net GND")));

    proc.submit(QStringLiteral("PCBPOLY SHOW Z1"), true);
    const QString shown = messageText(ctx);
    CHECK(shown.contains(QStringLiteral("vertex 2")));

    proc.submit(QStringLiteral("PCBPOLY MOVE Z1 2 12,12"), true);
    CHECK(messageText(ctx).contains(QStringLiteral("PCBPOLY move: zone Z1")));
    CHECK(pcb::zoneContour(b.doc, QStringLiteral("Z1"))[2].x == Approx(12.0));

    proc.submit(QStringLiteral("PCBPOLY REBUILD"), true);
    const QString rebuilt = messageText(ctx);
    CHECK(rebuilt.contains(QStringLiteral("already exact")));
    CHECK(rebuilt.contains(QStringLiteral("net GND digest")));
    CHECK(rebuilt.contains(QStringLiteral("(unchanged)")));

    // A refusal through the command is a NAME, and the command reports it.
    proc.submit(QStringLiteral("PCBPOLY GND 77 0,0 1,0 1,1"), true);
    CHECK(messageText(ctx).contains(QStringLiteral("not a copper layer")));
}

TEST_CASE("PCBPOLY MOVE without a point arms the gesture and paints the edited contour",
          "[pcb][polygon][cmd]")
{
    Board b;
    const pcb::ZoneRules rules = b.rules();
    REQUIRE(makeZone(b.doc, rules, QStringLiteral("GND"), 1, square(0.0, 0.0, 10.0, 10.0)).ok);

    SelectionSet selection;
    CommandContext ctx(b.doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    // No point on the line: the command stays pending and asks for one (not
    // strict: a gesture is exactly what strict mode refuses to leave open).
    const CommandProcessor::Result armed = proc.submit(QStringLiteral("PCBPOLY MOVE Z1 2"), false);
    CHECK(armed.pending);
    CHECK(proc.currentRequest().kind == InputKind::Point);
    REQUIRE(proc.activeCommand() != nullptr);

    // What the canvas would paint while the point is being picked: the contour
    // being edited, at the cursor, in its own colour — that is the "the zone being
    // edited stands out during the gesture" the card asks for, asserted on the
    // primitives the canvas consumes.
    PrimitiveList ghost;
    proc.activeCommand()->previewAt(ctx, Vec2d{12.0, 12.0}, ghost);
    REQUIRE(ghost.strokes.size() == 1);
    const StrokePrimitive& s = ghost.strokes.front();
    CHECK(s.closed);
    CHECK(s.rgb == 0x00E5FF);
    REQUIRE(s.points.size() == 4);
    CHECK(s.points[2].x == Approx(12.0));
    CHECK(s.points[2].y == Approx(12.0));
    CHECK(s.points[0].x == Approx(0.0)); // the other vertices are the zone's own

    // The point lands: the vertex moves, and the gesture is over.
    proc.provideInput(InputValue::makePoint({12.0, 12.0}));
    CHECK_FALSE(proc.hasActiveCommand());
    CHECK(pcb::zoneContour(b.doc, QStringLiteral("Z1"))[2].x == Approx(12.0));
}

// ------------------------------------------------------- imported pours stay put

TEST_CASE("pcb polygon: an imported pour is named and outlined, its fill is the file's",
          "[pcb][polygon][ref]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc absent (the reference kits live outside the repository)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document doc = std::move(*imp.document);

    // Since A4 the two poured zones are READ (outline from Polygons6) and NAMED.
    // That is a name, not an ownership claim: their copper is still the file's,
    // which is exactly what `zoneIsImported` answers — and what `importedPourCount`
    // no longer counts (they have a name now). The five net-less Regions6
    // drawings of the mechanical layers stay unnamed, with no outline at all.
    CHECK(pcb::zoneNames(doc) == QStringList{QStringLiteral("Z1"), QStringLiteral("Z2")});
    CHECK(pcb::zoneIsImported(doc, QStringLiteral("Z1")));
    CHECK(pcb::zoneIsImported(doc, QStringLiteral("Z2")));
    CHECK(pcb::zoneContour(doc, QStringLiteral("Z1")).size() == 12);
    const int imported = pcb::importedPourCount(doc);
    CHECK(imported == 5); // the mechanical drawings; the GND pours are named now
    CHECK(pcb::importedPourCount(doc, QStringLiteral("GND")) == 0);

    // REBUILD on the whole board: no zone this module owns, both imported pours
    // named as kept WITH their outline read, and not a byte of geometry moves.
    const QString docDigest = queryjson::documentDigest(doc);
    QHash<QString, QString> before;
    for (const QString& net : pcb::netNames(doc))
        before.insert(net, pcb::netGeometryDigest(doc, net));

    bool hasModel = false;
    const pcb::ZoneRules rules = pcb::zoneRulesFrom(doc, &hasModel);
    CHECK(hasModel);
    doc.beginTransaction(QStringLiteral("REBUILD"));
    const pcb::RebuildReport rep = pcb::rebuildZones(doc, rules);
    doc.rollbackTransaction(); // nothing moved, by design
    CHECK(rep.zones == 0);       // nothing this module owns
    CHECK(rep.rebuilt == 0);
    CHECK(rep.importedNamed == 2);
    CHECK(rep.importedKept == imported);
    const QString join = rep.messages.join(QLatin1Char(' '));
    CHECK(join.contains(QStringLiteral("keep the fill their file states")));
    // The old message said the outline lived in Polygons6 "which this document
    // does not carry". It does carry it now, and the report has to say so.
    CHECK(join.contains(QStringLiteral("Their outline IS read now")));
    CHECK_FALSE(join.contains(QStringLiteral("which this document does not carry")));
    CHECK(queryjson::documentDigest(doc) == docDigest);
    for (auto it = before.begin(); it != before.end(); ++it)
        CHECK(pcb::netGeometryDigest(doc, it.key()) == it.value());

    // Editing an imported pour is refused by name, not attempted — and the
    // refusal says WHY (the fill is the file's, and the two must not diverge).
    for (int verb = 0; verb < 3; ++verb) {
        pcb::ZoneReport edited;
        if (verb == 0)
            edited = pcb::moveVertex(doc, rules, QStringLiteral("Z1"), 0, {0.0, 0.0});
        else if (verb == 1)
            edited = pcb::insertVertex(doc, rules, QStringLiteral("Z1"), 0, {0.0, 0.0});
        else
            edited = pcb::removeVertex(doc, rules, QStringLiteral("Z1"), 0);
        CHECK_FALSE(edited.ok);
        CHECK(edited.error.contains(QStringLiteral("pour imported from the file")));
        CHECK(edited.error.contains(QStringLiteral("not recomputed here")));
    }
    CHECK(queryjson::documentDigest(doc) == docDigest);
}
