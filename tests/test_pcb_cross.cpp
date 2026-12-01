#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QString>

#include <cmath>
#include <vector>

#include "cmd/CommandProcessor.h"

#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Drc.h"
#include "pcb/Ratsnest.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

#include "PcbPourFixture.h"

// PCB-RT1 — CROSS: the hop that has to go THROUGH an obstruction.
//
// The practitioner's verdict on the router (card t_7f02f5e3, 2026-11-30) names
// exactly one blocking gesture: « bloque sur le croisement d'obstacle (ACROSS) ».
// This file makes that gesture a measurement instead of a sentence. Every claim
// below is built so that it can FAIL:
//
//   * WALKAROUND draws ONE dogleg at the offset the blocking set implies; when
//     that single run lands in other copper it refuses ("the detour's piece N was
//     refused"), and when the obstruction spans more than kWalkaroundLimit on
//     both sides it refuses by naming the distance. Both are the ACROSS case;
//   * PUSHSHOVE refuses a track running ACROSS the candidate by name — a
//     perpendicular displacement can never clear a crossing;
//   * CROSS takes the hop through: a wider dogleg when one exists, a via pair and
//     a run on another copper layer when none does. The continuity is proved by
//     the RATSNEST (edges 0), never by "some copper was written";
//   * a crossing that cannot be measured is REFUSED BY NAME and writes NOTHING —
//     no segment, no via, not even a half hop;
//   * on the real S5M0PCBA1 board, the site the practitioner routes (the D10
//     cluster) reproduces the refusal with the object and the rule in the
//     message, and PCBDRC stays at 0 violations.
//
// The reference board lives outside the repository: that case SKIPs when the file
// is absent, it never goes red.

using namespace viki;
using Catch::Approx;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

// One transaction for everything a test builds, exactly as the commands do it.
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

pcb::DesignRule rule(const QString& kind, const QString& name, int priority, const QString& param,
                     const QString& value)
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

// The four rules a route asks for, with the reference board's own vocabulary. The
// RoutingVias rule is what a crossing via is SIZED from: without it a CROSS has no
// diameter to probe and must refuse rather than invent one.
pcb::RuleLibrary libraryWith(double widthMm, double gapMm, double viaMm = 0.6,
                             double holeMm = 0.3)
{
    std::vector<pcb::DesignRule> rules;
    pcb::DesignRule width = rule(QStringLiteral("Width"), QStringLiteral("Width"), 1,
                                 QStringLiteral("MINLIMIT"), QStringLiteral("0.1mm"));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"), QStringLiteral("10mm")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFEREDWIDTH"),
                                              QString::number(widthMm, 'f', 4)
                                                  + QStringLiteral("mm")));
    rules.push_back(width);
    rules.push_back(rule(QStringLiteral("Clearance"), QStringLiteral("Clearance"), 1,
                         QStringLiteral("GAP"),
                         QString::number(gapMm, 'f', 4) + QStringLiteral("mm")));
    rules.push_back(rule(QStringLiteral("RoutingCorners"), QStringLiteral("RoutingCorners"), 1,
                         QStringLiteral("CORNERSTYLE"), QStringLiteral("45-Degree")));
    pcb::DesignRule vias = rule(QStringLiteral("RoutingVias"), QStringLiteral("RoutingVias"), 1,
                                QStringLiteral("WIDTH"),
                                QString::number(viaMm, 'f', 4) + QStringLiteral("mm"));
    vias.params.push_back(pcb::makeRuleParam(QStringLiteral("HOLEWIDTH"),
                                             QString::number(holeMm, 'f', 4)
                                                 + QStringLiteral("mm")));
    rules.push_back(vias);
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

int countRole(const Document& doc, const QString& role)
{
    int n = 0;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("pcb.role")).toString() == role)
            ++n;
    }
    return n;
}

// The net's own ratsnest: 0 edges is the electrical continuity of the hop, and
// nothing else proves it.
int netEdges(const Document& doc, const QString& net)
{
    const pcb::RatsnestReport r = pcb::computeRatsnest(doc, net);
    return r.netsDetail.empty() ? 0 : r.netsDetail.front().edges;
}

pcb::RouteReport route(Document& doc, pcb::RouteRequest req, const pcb::NetClassSet& classes,
                       const pcb::RuleLibrary& lib, const pcb::ClearanceMatrix& matrix)
{
    pcb::RouteReport rep;
    TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
    rep = pcb::traceRoute(doc, req, classes, lib, matrix);
    if (rep.ok)
        tx.commit();
    else
        tx.rollback();
    return rep;
}

} // namespace

// ------------------------------------------------------- the ACROSS reproduction

TEST_CASE("CROSS: a wall no detour can clear is crossed through a via pair", "[pcb][rt1]")
{
    Document doc;
    {
        OpenTx tx(doc);
        // A wall of another net, 60 mm long, straight across the hop. Both sides
        // are past kWalkaroundLimit, so no lateral detour exists at all: this is
        // the ACROSS case in its purest form.
        addTrack(doc, Vec2d{-30.0, 0.0}, Vec2d{30.0, 0.0}, 0.2, 1, QStringLiteral("OTHER"));
        // The net's two pads, on every copper layer (74), so the hop is a real
        // connection and its continuity can be measured by the ratsnest.
        addRectPad(doc, Vec2d{0.0, -8.0}, 1.2, 74, QStringLiteral("SIG"), QStringLiteral("J1"),
                   QStringLiteral("1"));
        addRectPad(doc, Vec2d{0.0, 8.0}, 1.2, 74, QStringLiteral("SIG"), QStringLiteral("J1"),
                   QStringLiteral("2"));
        // The bottom layer is used by the board (a far-away track of a third net),
        // so a crossing has a layer to go to — and it is empty where it matters.
        addTrack(doc, Vec2d{25.0, -20.0}, Vec2d{30.0, -20.0}, 0.2, 32,
                 QStringLiteral("FAR"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    REQUIRE(pcb::runDrc(doc, classes, lib, matrix).totalViolations() == 0);
    const QString digestBefore = queryjson::documentDigest(doc);
    CHECK(netEdges(doc, QStringLiteral("SIG")) == 1); // the hop is missing

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.width = 0.25;
    req.angle = 90;
    req.points = {{Vec2d{0.0, -8.0}, 0}, {Vec2d{0.0, 8.0}, 0}};

    // ---- STOP, WALKAROUND, PUSHSHOVE: three refusals, and the wall named.
    for (const pcb::ConflictMode mode :
         {pcb::ConflictMode::Stop, pcb::ConflictMode::Walkaround,
          pcb::ConflictMode::PushShove}) {
        pcb::RouteRequest r = req;
        r.conflict = mode;
        const pcb::RouteReport rep = route(doc, r, classes, lib, matrix);
        INFO(pcb::conflictModeName(mode).toStdString() << ": "
                                                       << rep.messages.join(QStringLiteral(" | "))
                                                              .toStdString());
        CHECK_FALSE(rep.ok);
        CHECK(rep.segments == 0);
        // The three modes name three different reasons — that is the point: none
        // of them crosses.
        if (mode == pcb::ConflictMode::Walkaround)
            CHECK(rep.messages.join(QStringLiteral(" | "))
                      .contains(QStringLiteral("aside (limit")));
        if (mode == pcb::ConflictMode::PushShove)
            CHECK(rep.messages.join(QStringLiteral(" | "))
                      .contains(QStringLiteral("runs ACROSS")));
        CHECK(queryjson::documentDigest(doc) == digestBefore);
    }

    // ---- CROSS: through the wall, on the bottom layer, two barrels.
    req.conflict = pcb::ConflictMode::Cross;
    const pcb::RouteReport rep = route(doc, req, classes, lib, matrix);
    INFO(rep.messages.join(QStringLiteral(" | ")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.crossings == 1);
    CHECK(rep.crossedVias == 2);
    CHECK(rep.vias == 2);
    CHECK(rep.crossDetours == 0);
    // Three pieces: down to the first via, across on layer 32, up to the pad.
    CHECK(rep.segments == 3);
    CHECK(rep.created.size() == 3);
    CHECK(rep.viasCreated.size() == 2);
    CHECK(rep.crossRoutes.size() == 1);

    // The copper really did change layer: the middle piece is on 32, and its two
    // ends sit on the barrels.
    bool sawBottomRun = false;
    for (const EntityId id : rep.created) {
        const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(id));
        if (!p)
            continue;
        if (p->extra().value(QStringLiteral("pcb.layer")).toInt(0) != 32)
            continue;
        if (p->vertices().size() != 2)
            continue;
        const Vec2d u = p->vertices()[0].pos, v = p->vertices()[1].pos;
        if (std::abs(u.x) < 1e-6 && std::abs(v.x) < 1e-6 && std::abs(u.y + v.y) < 1e-6)
            sawBottomRun = true;
    }
    CHECK(sawBottomRun);

    // The electrical continuity the card asks to see: the ratsnest of the net has
    // nothing left to join.
    CHECK(netEdges(doc, QStringLiteral("SIG")) == 0);
    // ... and the crossing wrote no violation: the guardrail is the probe.
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    INFO(pcb::drcToText(drcAfter, QStringLiteral("after")).toStdString());
    CHECK(drcAfter.totalViolations() == 0);

    // ONE undo takes the whole crossing back: three tracks and two vias. (Depth 2
    // is "the board was built" plus "the route"; the route must add exactly ONE.)
    CHECK(doc.undoDepth() == 2);
    doc.undo();
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    CHECK(countRole(doc, QStringLiteral("via")) == 0);
    CHECK(netEdges(doc, QStringLiteral("SIG")) == 1);
}

TEST_CASE("CROSS: when no lateral offset is free, a wider dogleg is searched and taken", "[pcb][rt1]")
{
    Document doc;
    {
        OpenTx tx(doc);
        // Pad 1 sits on the hop; pads A and C block the two offsets a WALKAROUND
        // would pick, and pad B sits exactly on the run the dogleg draws. The
        // single dogleg therefore lands in copper — the refusal the practitioner
        // hit — while an offset of 2.65 mm is clear.
        addRectPad(doc, Vec2d{5.0, 0.0}, 0.6, 1, QStringLiteral("OTHER"), QStringLiteral("U3"),
                   QStringLiteral("1"));
        addRectPad(doc, Vec2d{5.0, 0.6}, 0.6, 1, QStringLiteral("OTHER"), QStringLiteral("U3"),
                   QStringLiteral("2"));
        addRectPad(doc, Vec2d{5.0, -0.6}, 0.6, 1, QStringLiteral("OTHER"), QStringLiteral("U3"),
                   QStringLiteral("3"));
        addRectPad(doc, Vec2d{5.0, 1.5}, 0.4, 1, QStringLiteral("OTHER"), QStringLiteral("U3"),
                   QStringLiteral("4"));
        // ... and the same on the other side, so the near side is not a free ride:
        // the only way through is FURTHER OUT than the envelope.
        addRectPad(doc, Vec2d{5.0, -1.5}, 0.4, 1, QStringLiteral("OTHER"), QStringLiteral("U3"),
                   QStringLiteral("5"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    REQUIRE(pcb::runDrc(doc, classes, lib, matrix).totalViolations() == 0);
    const QString digestBefore = queryjson::documentDigest(doc);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.width = 0.25;
    req.angle = 90;
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{10.0, 0.0}, 0}};

    // WALKAROUND: one dogleg, and it lands in pad B.
    req.conflict = pcb::ConflictMode::Walkaround;
    const pcb::RouteReport walk = route(doc, req, classes, lib, matrix);
    INFO(walk.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK_FALSE(walk.ok);
    CHECK(walk.messages.join(QStringLiteral(" | ")).contains(QStringLiteral("would leave")));
    CHECK(walk.messages.join(QStringLiteral(" | ")).contains(QStringLiteral("mm are required")));
    CHECK(queryjson::documentDigest(doc) == digestBefore);

    // CROSS: the same detour, searched wider.
    req.conflict = pcb::ConflictMode::Cross;
    const pcb::RouteReport rep = route(doc, req, classes, lib, matrix);
    INFO(rep.messages.join(QStringLiteral(" | ")).toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.crossDetours == 1);
    CHECK(rep.crossings == 0);   // the layer never changed
    CHECK(rep.vias == 0);
    CHECK(rep.segments == 3);
    CHECK(rep.created.size() == 3);

    // The offset run is further out than the one the single dogleg would have
    // taken (1.325 mm, where pad B sits): the search moved it past the copper.
    bool sawWiderRun = false;
    for (const EntityId id : rep.created) {
        const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(id));
        if (!p || p->vertices().size() != 2)
            continue;
        const double y0 = p->vertices()[0].pos.y, y1 = p->vertices()[1].pos.y;
        if (std::abs(y0 - y1) < 1e-9 && std::abs(y0) > 1.33 && std::abs(y0) <= 25.0)
            sawWiderRun = true;
    }
    CHECK(sawWiderRun);
    CHECK(pcb::runDrc(doc, classes, lib, matrix).totalViolations() == 0);
}

TEST_CASE("CROSS: a crossing that cannot be measured is refused by name and writes nothing",
          "[pcb][rt1]")
{
    Document doc;
    EntityId bottomWall = kInvalidEntityId;
    {
        OpenTx tx(doc);
        // The same wall on BOTH copper layers: nothing to go round (60 mm across),
        // nowhere to dive to.
        addTrack(doc, Vec2d{-30.0, 0.0}, Vec2d{30.0, 0.0}, 0.2, 1, QStringLiteral("OTHER"));
        bottomWall = addTrack(doc, Vec2d{-30.0, 0.0}, Vec2d{30.0, 0.0}, 0.2, 32,
                              QStringLiteral("OTHER2"));
        addRectPad(doc, Vec2d{0.0, -8.0}, 1.2, 74, QStringLiteral("SIG"), QStringLiteral("J1"),
                   QStringLiteral("1"));
        addRectPad(doc, Vec2d{0.0, 8.0}, 1.2, 74, QStringLiteral("SIG"), QStringLiteral("J1"),
                   QStringLiteral("2"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const QString digestBefore = queryjson::documentDigest(doc);
    const int viasBefore = countRole(doc, QStringLiteral("via"));
    REQUIRE(viasBefore == 0);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.width = 0.25;
    req.angle = 90;
    req.conflict = pcb::ConflictMode::Cross;
    req.points = {{Vec2d{0.0, -8.0}, 0}, {Vec2d{0.0, 8.0}, 0}};

    const pcb::RouteReport rep = route(doc, req, classes, lib, matrix);
    const QString log = rep.messages.join(QStringLiteral(" | "));
    INFO(log.toStdString());
    CHECK_FALSE(rep.ok);
    CHECK(rep.segments == 0);
    CHECK(rep.vias == 0);
    CHECK(rep.crossings == 0);
    // One of the two carries the why, and nothing else claims to.
    CHECK_FALSE(rep.error.isEmpty());
    // The refusal NAMES the copper and the rule it broke, in the crossing's terms.
    CHECK(log.contains(QStringLiteral("OTHER2")));
    CHECK(log.contains(QStringLiteral("0.2000 mm required")));
    // Nothing was written — no half hop, no orphan barrel.
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    CHECK(countRole(doc, QStringLiteral("via")) == 0);
    (void)bottomWall;
}

// ------------------------------------------------------------------ the grammar

TEST_CASE("CROSS is a PCBROUTE option and a mid-gesture keyword", "[pcb][rt1][cmd]")
{
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor proc{ctx};
    registerBuiltinCommands(proc);
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{-30.0, 0.0}, Vec2d{30.0, 0.0}, 0.2, 1, QStringLiteral("OTHER"));
        addRectPad(doc, Vec2d{0.0, -8.0}, 1.2, 74, QStringLiteral("SIG"), QStringLiteral("J1"),
                   QStringLiteral("1"));
        addRectPad(doc, Vec2d{0.0, 8.0}, 1.2, 74, QStringLiteral("SIG"), QStringLiteral("J1"),
                   QStringLiteral("2"));
        addTrack(doc, Vec2d{25.0, -20.0}, Vec2d{30.0, -20.0}, 0.2, 32,
                 QStringLiteral("FAR"));
    }
    doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.25, 0.2)));
    const auto log = [&ctx] {
        return QStringList(ctx.messages().begin(), ctx.messages().end())
            .join(QLatin1Char('\n'));
    };

    // The inline form: the option reaches the router and the report says what it did.
    proc.submit(QStringLiteral("PCBROUTE CONFLICT CROSS NET SIG LAYER 1 WIDTH 0.25 ANGLE 90 "
                               "0,-8 0,8"),
                /*strict=*/true);
    INFO(log().toStdString());
    CHECK(log().contains(QStringLiteral("conflict   CROSS")));
    CHECK(log().contains(QStringLiteral("crossed    1 hop(s) went THROUGH")));
    CHECK(log().contains(QStringLiteral("2 via(s)")));

    // The mid-gesture keyword, the way the canvas feeds Shift+R until CROSS shows up.
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{-30.0, 0.0}, Vec2d{30.0, 0.0}, 0.2, 1, QStringLiteral("OTHER2"));
        addRectPad(doc, Vec2d{0.0, -8.0}, 1.2, 74, QStringLiteral("SIG2"), QStringLiteral("J2"),
                   QStringLiteral("1"));
        addRectPad(doc, Vec2d{0.0, 8.0}, 1.2, 74, QStringLiteral("SIG2"), QStringLiteral("J2"),
                   QStringLiteral("2"));
        addTrack(doc, Vec2d{25.0, -20.0}, Vec2d{30.0, -20.0}, 0.2, 32,
                 QStringLiteral("FAR"));
    }
    proc.submit(QStringLiteral("PCBROUTE NET SIG2 LAYER 1 WIDTH 0.25 ANGLE 90"),
                /*strict=*/false);
    CHECK(proc.activeCommand() != nullptr);
    // Shift+R, three times: Stop -> Walkaround -> PushShove -> Cross. The canvas
    // feeds the same keyword, then the same NEXT the prompt takes.
    CommandProcessor::Result cycled;
    for (int i = 0; i < 3; ++i) {
        proc.provideInput(InputValue::makeKeyword(QStringLiteral("CONFLICT")));
        cycled = proc.provideInput(InputValue::makeText(QStringLiteral("NEXT")));
    }
    INFO(log().toStdString());
    CHECK(cycled.prompt.contains(QStringLiteral("conflict CROSS")));
    CHECK(log().contains(QStringLiteral("conflict mode CROSS")));
    CHECK(log().contains(QStringLiteral("goes THROUGH")));
    // Setting it by name is the same path, without a cycle.
    proc.provideInput(InputValue::makeKeyword(QStringLiteral("CONFLICT")));
    proc.provideInput(InputValue::makeText(QStringLiteral("ACROSS")));
    CHECK(log().contains(QStringLiteral("conflict mode CROSS")));
    proc.submit(QStringLiteral("CANCEL"), /*strict=*/false);
}

// ------------------------------------------------------------- the real board

namespace {

struct BoardSite {
    // The imported document OWNS the entity table: the import result has to
    // outlive `doc`, so it is a member and not a local of `open()`.
    PcbDocImportResult imported;
    Document* doc = nullptr;
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;

    // `keepPours` = route the board the FILE actually holds. The pour cases of
    // this file remove the fill (PcbPourFixture.h) because they prove the CROSS
    // mechanism, not the pour mechanism; the CLI never removes it, so a case that
    // claims to reproduce the CLI has to keep it (PCB-RT1b).
    bool open(const char* board, bool keepPours = false)
    {
        if (!QFileInfo::exists(pcbRef(board)))
            return false;
        imported = importPcbDoc(pcbRef(board));
        if (!imported.ok)
            return false;
        doc = imported.document.get();
        // PCB-POURS-B — the file's GND fill IS copper for PCBDRC now
        // (PcbPourFixture.h): this case proves the CROSS mechanism, so the pours
        // leave the fixture first.
        if (!keepPours)
            removePours(*doc);
        classes = imported.classSet;
        lib = imported.ruleLibrary;
        pcb::pcbDesignFromJson(doc->pcbDesign(), classes, lib, matrix);
        return true;
    }

    // A pad found BY DESIGNATOR, with the centre the importer drew: the case
    // names its own site instead of pasting a coordinate that drifts.
    bool padCentre(const QString& comp, const QString& pad, Vec2d& out) const
    {
        for (EntityId id : doc->drawOrder()) {
            const Entity* e = doc->entity(id);
            if (!e)
                continue;
            const QJsonObject& x = e->extra();
            if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
                continue;
            if (x.value(QStringLiteral("pcb.comp")).toString() != comp
                || x.value(QStringLiteral("pcb.pad")).toString() != pad)
                continue;
            const auto* p = dynamic_cast<const PolylineEntity*>(e);
            if (!p || p->vertices().empty())
                continue;
            Vec2d c{0.0, 0.0};
            for (const PolyVertex& v : p->vertices())
                c += v.pos;
            out = c / double(p->vertices().size());
            return true;
        }
        return false;
    }
};

// The net's own ratsnest, for the continuity proof.
int netEdgesOf(const BoardSite& site, const QString& net)
{
    const pcb::RatsnestReport r = pcb::computeRatsnest(*site.doc, net);
    return r.netsDetail.empty() ? 0 : r.netsDetail.front().edges;
}

pcb::RouteReport routeOn(BoardSite& site, pcb::RouteRequest req)
{
    pcb::RouteReport rep;
    TransactionScope tx(*site.doc, QStringLiteral("PCBROUTE"));
    rep = pcb::traceRoute(*site.doc, req, site.classes, site.lib, site.matrix);
    if (rep.ok)
        tx.commit();
    else
        tx.rollback();
    return rep;
}

} // namespace

TEST_CASE("CROSS on S5M0PCBA1: a real ACROSS hop is crossed by a via pair, DRC 0, ratsnest 0",
          "[pcb][rt1][board]")
{
    BoardSite site;
    if (!site.open("S5M0PCBA1"))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    Document& doc = *site.doc;

    // A real signal hop of the board: NetPIC24F_4 between the PICKIT header and
    // the micro. Its straight run is blocked by copper of other nets on layer 1,
    // the single dogleg the rules imply lands in copper, and push-and-shove has
    // nothing straight to displace. Measured 2026-11-30: CROSS takes it through
    // the bottom layer.
    Vec2d a, b;
    const bool haveSite = site.padCentre(QStringLiteral("PicKit"), QStringLiteral("4"), a)
                          && site.padCentre(QStringLiteral("PIC24F"), QStringLiteral("4"), b);
    REQUIRE(haveSite);
    INFO("PicKit.4 (" << a.x << ", " << a.y << ") -> PIC24F.4 (" << b.x << ", " << b.y << ")");

    const pcb::DrcReport drcBefore = pcb::runDrc(doc, site.classes, site.lib, site.matrix);
    CHECK(drcBefore.totalViolations() == 0);
    const QString digestBefore = queryjson::documentDigest(doc);
    // The reference board is fully routed, so the net is already complete: on
    // S5M0PCBA1 the ratsnest cannot show a hop being joined (it shows 0 before as
    // well as after). The 1 -> 0 transition is proved in the toy above, on the
    // SAME code path; here the ratsnest is used for what it can say — the crossing
    // added no gap.
    const int edgesBefore = netEdgesOf(site, QStringLiteral("NetPIC24F_4"));
    CHECK(edgesBefore == 0);
    int viasBefore = 0;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("pcb.role")).toString()
                     == QLatin1String("via")
            && e->extra().value(QStringLiteral("pcb.net")).toString()
                   == QLatin1String("NetPIC24F_4"))
            ++viasBefore;
    }

    pcb::RouteRequest req;
    req.net = QStringLiteral("NetPIC24F_4");
    req.layer = 1;
    req.width = 0.2;
    req.angle = 90;
    req.points = {{a, 0}, {b, 0}};

    // ---- STOP: measured, refused, nothing written.
    req.conflict = pcb::ConflictMode::Stop;
    const pcb::RouteReport stop = routeOn(site, req);
    const QString stopLog = stop.messages.join(QStringLiteral(" | "));
    INFO(stopLog.toStdString());
    CHECK_FALSE(stop.ok);
    CHECK(stop.segments == 0);
    // The refusal names the copper, the pair and the distance the rules ask for:
    // the ACROSS reproduction the card asks for, in the board's own words.
    CHECK(stopLog.contains(QStringLiteral("mm to net")));
    CHECK(stopLog.contains(QStringLiteral("mm required by the rules")));
    CHECK(queryjson::documentDigest(doc) == digestBefore);

    // ---- WALKAROUND: the ONE dogleg lands in copper (or the side is past the
    // limit). Either way it refuses, and says which.
    req.conflict = pcb::ConflictMode::Walkaround;
    const pcb::RouteReport walk = routeOn(site, req);
    const QString walkLog = walk.messages.join(QStringLiteral(" | "));
    INFO(walkLog.toStdString());
    CHECK_FALSE(walk.ok);
    CHECK(walk.segments == 0);
    CHECK(walkLog.contains(QStringLiteral("refused")));
    CHECK(queryjson::documentDigest(doc) == digestBefore);

    // ---- PUSHSHOVE: a crossing obstacle cannot be displaced; the mode says so.
    req.conflict = pcb::ConflictMode::PushShove;
    const pcb::RouteReport push = routeOn(site, req);
    const QString pushLog = push.messages.join(QStringLiteral(" | "));
    INFO(pushLog.toStdString());
    CHECK_FALSE(push.ok);
    CHECK(pushLog.contains(QStringLiteral("runs ACROSS")));
    CHECK(queryjson::documentDigest(doc) == digestBefore);

    // ---- CROSS: through, on the bottom layer, two barrels.
    req.conflict = pcb::ConflictMode::Cross;
    const pcb::RouteReport cross = routeOn(site, req);
    const QString crossLog = cross.messages.join(QStringLiteral(" | "));
    INFO(crossLog.toStdString());
    REQUIRE(cross.ok);
    // Exactly one of the two routes: a layer change here (the measured verdict).
    CHECK(cross.crossings == 1);
    CHECK(cross.crossDetours == 0);
    CHECK(cross.crossedVias == 2);
    CHECK(cross.viasCreated.size() == 2);
    CHECK(cross.created.size() == size_t(cross.segments));
    CHECK(cross.segments >= 3); // up to the via, the run below, up from the via
    CHECK(cross.crossRoutes.size() == 1);
    CHECK(cross.crossRoutes.front().contains(QStringLiteral("32")));

    // The copper really is on the other layer, and the two barrels are the ends.
    int onBottom = 0;
    for (const EntityId id : cross.created) {
        const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(id));
        if (p && p->extra().value(QStringLiteral("pcb.layer")).toInt(0) == 32)
            ++onBottom;
    }
    CHECK(onBottom >= 1);

    // The electrical continuity, proved by the ratsnest and by nothing else.
    CHECK(netEdgesOf(site, QStringLiteral("NetPIC24F_4")) == 0);
    // The guardrail: the probe refused everything that would have broken the
    // rules, so the DRC has nothing to add.
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, site.classes, site.lib, site.matrix);
    INFO(pcb::drcToText(drcAfter, QStringLiteral("after")).toStdString());
    CHECK(drcAfter.totalViolations() == drcBefore.totalViolations());

    // ONE undo takes the whole crossing back: the tracks AND the two barrels.
    doc.undo();
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    CHECK(netEdgesOf(site, QStringLiteral("NetPIC24F_4")) == edgesBefore);
    int viasLeft = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("pcb.role")).toString()
                     == QLatin1String("via")
            && e->extra().value(QStringLiteral("pcb.net")).toString()
                   == QLatin1String("NetPIC24F_4"))
            ++viasLeft;
    }
    CHECK(viasLeft == viasBefore); // the two barrels are gone, the board's own stay
}

// PCB-RT1b — THE SAME HOP, ON THE BOARD THE FILE ACTUALLY HOLDS.
//
// The case above removes the pours before it routes (PcbPourFixture.h), so what
// it proves is CROSS on a board vikiCAD never has in hand: S5M0PCBA1 ships a GND
// fill on layers 1 and 32, and the CLI routes the document as imported. Measured
// 2026-12-01 (card t_7dc7febb): the documented
//
//   PCBROUTE CONFLICT CROSS NET NetPIC24F_4 LAYER 1 WIDTH 0.2 ANGLE 90 \
//            170.05,43.3 162.375,45.15
//
// refused this very hop with « the two barrels would not fit inside a 7.6750 mm
// hop », while this case — CROSS FIRST on a fresh import, nothing before it —
// showed the fill itself was the difference and not any leftover state.
//
// A pour is not a wall (PCB-POURS-D): the copper a route writes CARVES it, and
// placeSegment/placeVia already do that. So the fill must not enter the crossing
// GEOMETRY either — the barrels land where they land on the pour-free board, and
// the price of it is the carve this case makes visible.
TEST_CASE("CROSS on S5M0PCBA1 with the file's own pours: the first probe of a fresh "
          "import crosses and carves the fill",
          "[pcb][rt1][board][pours]")
{
    BoardSite site;
    if (!site.open("S5M0PCBA1", /*keepPours=*/true))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    Document& doc = *site.doc;

    int pours = 0;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
        if (role == QLatin1String("region") || role == QLatin1String("region_hole"))
            ++pours;
    }
    REQUIRE(pours > 0); // the fixture is the point: the fill IS in the document

    Vec2d a, b;
    const bool haveSite = site.padCentre(QStringLiteral("PicKit"), QStringLiteral("4"), a)
                          && site.padCentre(QStringLiteral("PIC24F"), QStringLiteral("4"), b);
    REQUIRE(haveSite);

    const pcb::DrcReport drcBefore = pcb::runDrc(doc, site.classes, site.lib, site.matrix);
    CHECK(drcBefore.totalViolations() == 0);
    const QString digestBefore = queryjson::documentDigest(doc);
    CHECK(netEdgesOf(site, QStringLiteral("NetPIC24F_4")) == 0);

    pcb::RouteRequest req;
    req.net = QStringLiteral("NetPIC24F_4");
    req.layer = 1;
    req.width = 0.2;
    req.angle = 90;
    req.points = {{a, 0}, {b, 0}};
    req.conflict = pcb::ConflictMode::Cross;

    // CROSS FIRST: no STOP, no WALKAROUND, no PUSHSHOVE ran before it in this
    // process. Whatever the three refusals of the case above leave behind is not
    // available here, so a green result cannot come from it.
    const pcb::RouteReport cross = routeOn(site, req);
    INFO(cross.messages.join(QStringLiteral(" | ")).toStdString());
    REQUIRE(cross.ok);
    CHECK(cross.crossings == 1);
    CHECK(cross.crossedVias == 2);
    CHECK(cross.segments >= 3);

    // THE FILL DID NOT MOVE THE CROSSING: the same two barrels as on the
    // pour-free board, to the micron the report prints.
    const QString log = cross.messages.join(QStringLiteral(" | "));
    CHECK(log.contains(QStringLiteral("(165.902, 43.300)")));
    CHECK(log.contains(QStringLiteral("(164.498, 43.300)")));

    // The price is not silent: the copper crossed the fill and the fill was carved.
    CHECK(cross.carvedHops > 0);
    CHECK(cross.carvedArea > 0.0);

    // Nothing broken: the DRC measures the pours as copper and still finds nothing,
    // and the net did not gain a gap.
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, site.classes, site.lib, site.matrix);
    INFO(pcb::drcToText(drcAfter, QStringLiteral("after")).toStdString());
    CHECK(drcAfter.totalViolations() == 0);
    CHECK(netEdgesOf(site, QStringLiteral("NetPIC24F_4")) == 0);

    // ONE undo takes the crossing AND the carve back.
    doc.undo();
    CHECK(queryjson::documentDigest(doc) == digestBefore);
}

TEST_CASE("CROSS on S5M0PCBA1: a hop with no room anywhere is refused by name", "[pcb][rt1][board]")
{
    BoardSite site;
    if (!site.open("S5M0PCBA1"))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    Document& doc = *site.doc;

    // A hop that nothing clears: no lateral offset inside the limit, and the
    // bottom layer carries copper where the crossing run would have to go.
    // Measured 2026-11-30 on the +3V3_reg net (TOF_AVD.1 -> C7.2).
    Vec2d a, b;
    const bool haveSite = site.padCentre(QStringLiteral("TOF_AVD"), QStringLiteral("1"), a)
                          && site.padCentre(QStringLiteral("C7"), QStringLiteral("2"), b);
    REQUIRE(haveSite);
    INFO("TOF_AVD.1 (" << a.x << ", " << a.y << ") -> C7.2 (" << b.x << ", " << b.y << ")");

    const QString digestBefore = queryjson::documentDigest(doc);
    const pcb::DrcReport drcBefore = pcb::runDrc(doc, site.classes, site.lib, site.matrix);

    pcb::RouteRequest req;
    req.net = QStringLiteral("+3V3_reg");
    req.layer = 1;
    req.width = 0.2;
    req.angle = 90;
    req.conflict = pcb::ConflictMode::Cross;
    req.points = {{a, 0}, {b, 0}};

    const pcb::RouteReport rep = routeOn(site, req);
    const QString log = rep.messages.join(QStringLiteral(" | "));
    INFO(log.toStdString());
    CHECK_FALSE(rep.ok);
    CHECK(rep.segments == 0);
    CHECK(rep.vias == 0);
    CHECK(rep.crossings == 0);
    CHECK(rep.crossDetours == 0);
    // The refusal is NAMED: what stopped the detour, and what stopped the layer.
    CHECK(log.contains(QStringLiteral("no lateral offset clears the copper")));
    CHECK(log.contains(QStringLiteral("no layer change clears it either")));
    CHECK(log.contains(QStringLiteral("are required")));
    // ... and the board is exactly as it was: no half hop, no orphan barrel.
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    CHECK(pcb::runDrc(doc, site.classes, site.lib, site.matrix).totalViolations()
          == drcBefore.totalViolations());
}
