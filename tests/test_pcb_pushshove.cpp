#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "cmd/Keymap.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Drc.h"
#include "pcb/LayerTable.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

#include "PcbPourFixture.h"

// PCB-C1 — the conflict modes (Altium's Shift+R), and the two negotiations the
// router now performs. The claims, each built so that it can FAIL:
//
//   * STOP is the historic behaviour, byte for byte: a segment that breaks
//     clearance is refused, the document digest does not move, and the report
//     says `conflict STOP`;
//   * PUSHSHOVE displaces an existing straight track PERPENDICULARLY by the
//     measured shortfall (the displacement is reported, not assumed), its two
//     ends stay anchored, and PCBDRC reports 0 violations afterwards;
//   * a push that cannot work (a pad behind the track) is REFUSED BY NAME with
//     the object and the rule, and NOTHING is modified — not the obstacle, not
//     the candidate;
//   * WALKAROUND goes round a pad without moving it, in three measured pieces,
//     and PCBDRC reports 0 violations;
//   * IGNORE writes the segment and PCBDRC names exactly one violation (the
//     guardrail is real: the same board refuses in STOP);
//   * the mode is a command option, a mid-gesture keyword, and Shift+R in the
//     keymap — the key that KEYMAP.md used to list as a gap;
//   * on the real S5M0PCBA1 board: a candidate that stops in STOP pushes a real
//     track aside in PUSHSHOVE, PCBDRC stays at 0 violations, and ONE undo takes
//     the whole hop back (the shove included).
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

// A transaction the object's lifetime owns: everything a test builds lands in
// ONE transaction, exactly as the commands do it.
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

// The three rules a route asks for, with the reference board's own vocabulary.
pcb::RuleLibrary libraryWith(double widthMm, double gapMm)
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

const PolylineEntity* asPoly(const Document& doc, EntityId id)
{
    return dynamic_cast<const PolylineEntity*>(doc.entity(id));
}

QString vertsDigest(const Document& doc, EntityId id)
{
    const auto* p = asPoly(doc, id);
    if (!p)
        return QStringLiteral("(not a polyline)");
    QString out;
    for (const PolyVertex& v : p->vertices())
        out += QStringLiteral("%1,%2;")
                   .arg(v.pos.x, 0, 'f', 6)
                   .arg(v.pos.y, 0, 'f', 6);
    return out;
}

// Board rig for the command layer: a real CommandProcessor over a document that
// carries a design model, so PCBROUTE finds its rules.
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
    CommandProcessor::Result feed(const InputValue& v) { return processor.provideInput(v); }
    QString log() const { return QStringList(ctx.messages().begin(), ctx.messages().end()).join(QLatin1Char('\n')); }
};

} // namespace

// ------------------------------------------------------------------ STOP

TEST_CASE("conflict: STOP is the historic refusal and moves nothing", "[pcb][c1]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{-5.0, 0.0}, Vec2d{15.0, 0.0}, 0.25, 1, QStringLiteral("OTHER"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const QString before = queryjson::documentDigest(doc);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.conflict = pcb::ConflictMode::Stop; // the default, spelled out
    // 0.4 mm above a track of the same width: 0.15 mm of clearance where the
    // rules ask for 0.2 — the candidate MUST be refused.
    req.points = {{Vec2d{0.0, 0.4}, 0}, {Vec2d{10.0, 0.4}, 0}};

    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        if (rep.segments > 0)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(rep.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK_FALSE(rep.ok);
    CHECK(rep.segments == 0);
    CHECK(rep.refused == 1);
    CHECK(rep.mode == pcb::ConflictMode::Stop);
    CHECK(rep.shoved == 0);
    CHECK(rep.walkarounds == 0);
    CHECK(rep.messages.join(QLatin1Char('\n')).contains(QLatin1String("OTHER")));
    // Nothing was written and nothing moved: the whole document is identical.
    CHECK(queryjson::documentDigest(doc) == before);
    // ... and the default really is Stop: nobody has to ask for the old
    // behaviour, it is what you get by saying nothing.
    pcb::RouteRequest plain;
    CHECK(plain.conflict == pcb::ConflictMode::Stop);
}

// -------------------------------------------------------------- PUSHSHOVE

TEST_CASE("conflict: PUSHSHOVE displaces the obstacle by the measured shortfall",
          "[pcb][c1]")
{
    Document doc;
    EntityId obstacle = kInvalidEntityId;
    {
        OpenTx tx(doc);
        // The obstacle runs PAST both ends of the candidate, which is what makes
        // the anchored-end shove possible: its shoulders land outside the span
        // the new copper occupies.
        obstacle = addTrack(doc, Vec2d{-5.0, 0.0}, Vec2d{15.0, 0.0}, 0.25, 1,
                            QStringLiteral("OTHER"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    REQUIRE(drcBefore.totalViolations() == 0);
    const QString before = queryjson::documentDigest(doc);
    const QString obstacleBefore = vertsDigest(doc, obstacle);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.conflict = pcb::ConflictMode::PushShove;
    req.points = {{Vec2d{0.0, 0.4}, 0}, {Vec2d{10.0, 0.4}, 0}};

    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        REQUIRE(rep.ok);
        tx.commit();
    }
    INFO(rep.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK(rep.segments == 1);
    CHECK(rep.shoved == 1);
    REQUIRE(rep.shoves.size() == 1);
    CHECK(rep.shoves.front().id == obstacle);
    CHECK(rep.shoves.front().net == QLatin1String("OTHER"));
    // The measured displacement: 0.2 required - 0.15 measured = 0.05 mm, plus
    // the 0.1 micron of safety the router adds. Not "roughly": 0.0501.
    CHECK(rep.shoves.front().before == Approx(0.15).margin(1e-3));
    CHECK(rep.shoves.front().required == Approx(0.2).margin(1e-3));
    CHECK(rep.shoves.front().delta == Approx(0.0501).margin(1e-3));

    // The obstacle kept its two ends and gained two shoulders: 4 vertices, the
    // outer two EXACTLY where they were, the inner two displaced away from the
    // candidate (negative y) by the reported delta.
    const auto* p = asPoly(doc, obstacle);
    REQUIRE(p);
    REQUIRE(p->vertices().size() == 4);
    CHECK(p->vertices().front().pos.x == Approx(-5.0).margin(1e-9));
    CHECK(p->vertices().front().pos.y == Approx(0.0).margin(1e-9));
    CHECK(p->vertices().back().pos.x == Approx(15.0).margin(1e-9));
    CHECK(p->vertices().back().pos.y == Approx(0.0).margin(1e-9));
    CHECK(p->vertices()[1].pos.y == Approx(-rep.shoves.front().delta).margin(1e-6));
    CHECK(p->vertices()[2].pos.y == Approx(-rep.shoves.front().delta).margin(1e-6));
    // Its ends are the SAME nodes, so whatever the net connects to is intact.
    CHECK(p->vertices()[1].pos.x == Approx(-5.0).margin(1e-9));
    CHECK(p->vertices()[2].pos.x == Approx(15.0).margin(1e-9));

    // The board moved, but the rule check did not complain: the shove was
    // measured, not hoped for.
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    INFO(pcb::drcToText(drcAfter, QStringLiteral("after")).toStdString());
    CHECK(drcAfter.totalViolations() == drcBefore.totalViolations());
    CHECK(drcAfter.clearanceViolations == 0);
    CHECK(drcAfter.widthViolations == 0);
    CHECK(queryjson::documentDigest(doc) != before);
    // ONE undo takes the hop AND the shove back: the whole gesture is one entry.
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == before);
    CHECK(vertsDigest(doc, obstacle) == obstacleBefore);
}

TEST_CASE("conflict: a push that cannot work is refused by name and modifies nothing",
          "[pcb][c1]")
{
    Document doc;
    EntityId obstacle = kInvalidEntityId;
    {
        OpenTx tx(doc);
        obstacle = addTrack(doc, Vec2d{-5.0, 0.0}, Vec2d{15.0, 0.0}, 0.25, 1,
                            QStringLiteral("OTHER"));
        // A pad of a third net sits 0.225 mm below the track: legal now, and in
        // the way of the 0.05 mm the shove needs — so the shove has nowhere to
        // go and has to SAY SO instead of violating a clearance.
        addRectPad(doc, Vec2d{5.0, -0.6}, 0.5, 1, QStringLiteral("THIRD"), QStringLiteral("U9"),
                   QStringLiteral("1"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    REQUIRE(pcb::runDrc(doc, classes, lib, matrix).totalViolations() == 0);
    const QString before = queryjson::documentDigest(doc);
    const QString obstacleBefore = vertsDigest(doc, obstacle);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.conflict = pcb::ConflictMode::PushShove;
    req.points = {{Vec2d{0.0, 0.4}, 0}, {Vec2d{10.0, 0.4}, 0}};

    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        if (rep.segments > 0)
            tx.commit();
        else
            tx.rollback();
    }
    const QString log = rep.messages.join(QLatin1Char('\n'));
    INFO(log.toStdString());
    CHECK_FALSE(rep.ok);
    CHECK(rep.segments == 0);
    CHECK(rep.refused == 1);
    CHECK(rep.shoved == 0);
    // The refusal NAMES the object and the rule it would have broken.
    CHECK(log.contains(QLatin1String("OTHER")));
    CHECK(log.contains(QLatin1String("THIRD")));
    CHECK(log.contains(QLatin1String("required")));
    // Nothing was modified — not the obstacle, not the candidate, not the pad.
    CHECK(queryjson::documentDigest(doc) == before);
    CHECK(vertsDigest(doc, obstacle) == obstacleBefore);
}

// ------------------------------------------------------------- WALKAROUND

TEST_CASE("conflict: WALKAROUND goes round a pad and leaves it where it is", "[pcb][c1]")
{
    Document doc;
    EntityId pad = kInvalidEntityId;
    {
        OpenTx tx(doc);
        // A pad of another net sits right on the straight path.
        pad = addRectPad(doc, Vec2d{5.0, 0.0}, 0.6, 1, QStringLiteral("OTHER"),
                         QStringLiteral("U3"), QStringLiteral("3"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const QString padBefore = vertsDigest(doc, pad);
    REQUIRE(pcb::runDrc(doc, classes, lib, matrix).totalViolations() == 0);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.conflict = pcb::ConflictMode::Walkaround;
    req.points = {{Vec2d{0.0, 0.0}, 0}, {Vec2d{10.0, 0.0}, 0}};

    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        REQUIRE(rep.ok);
        tx.commit();
    }
    INFO(rep.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK(rep.walkarounds == 1);
    // Three pieces: the connector up, the run beside the pad, the connector down.
    CHECK(rep.segments == 3);
    CHECK(rep.walkaroundSegments == 2);
    CHECK(rep.shoved == 0); // a detour MOVES NOTHING
    CHECK(vertsDigest(doc, pad) == padBefore);

    // The detour's offset is the one the rules imply: pad half-height 0.3 +
    // 0.2 required + 0.125 of track half-width + the 0.1 micron of safety.
    // 10 mm of run plus the two 0.6251 mm connectors, on the far side of the pad.
    CHECK(rep.length == Approx(10.0 + 2.0 * 0.6251).margin(1e-3));
    // Where the copper actually went: the middle piece runs above the pad.
    bool sawOffsetRun = false;
    for (const EntityId id : rep.created) {
        const auto* p = asPoly(doc, id);
        if (!p || p->vertices().size() != 2)
            continue;
        if (std::abs(p->vertices()[0].pos.y - 0.6251) < 1e-6
            && std::abs(p->vertices()[1].pos.y - 0.6251) < 1e-6)
            sawOffsetRun = true;
    }
    CHECK(sawOffsetRun);

    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    INFO(pcb::drcToText(drcAfter, QStringLiteral("after")).toStdString());
    CHECK(drcAfter.clearanceViolations == 0);
    CHECK(drcAfter.widthViolations == 0);
    CHECK(drcAfter.totalViolations() == 0);
}

// ----------------------------------------------------------------- IGNORE

TEST_CASE("conflict: IGNORE writes it and PCBDRC names the violation", "[pcb][c1]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{-5.0, 0.0}, Vec2d{15.0, 0.0}, 0.25, 1, QStringLiteral("OTHER"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWith(0.25, 0.2);
    const pcb::ClearanceMatrix matrix;
    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    REQUIRE(drcBefore.clearanceViolations == 0);

    pcb::RouteRequest req;
    req.net = QStringLiteral("SIG");
    req.layer = 1;
    req.conflict = pcb::ConflictMode::Ignore;
    req.points = {{Vec2d{0.0, 0.4}, 0}, {Vec2d{10.0, 0.4}, 0}};

    pcb::RouteReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        REQUIRE(rep.ok);
        tx.commit();
    }
    CHECK(rep.segments == 1);
    CHECK(rep.ignored == 1);
    CHECK(rep.forced == 1);
    CHECK(rep.shoved == 0);
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcAfter.clearanceViolations == 1);
    CHECK(drcAfter.totalViolations() == drcBefore.totalViolations() + 1);
}

// ------------------------------------------------------------ the interface

TEST_CASE("conflict: a keymap.json seeded before the row existed does not keep the key dead",
          "[pcb][c1][cmd]")
{
    // The upgrade path, which is the whole point of the card: the file on disk is
    // what the running app reads, and the seed wrote {"status":"gap","key":""}
    // for Shift+R. If that entry unbound the key, the row would be implemented in
    // the code and dead in the application — the écart would survive its own fix.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    QJsonArray bindings;
    {
        QJsonObject stale;
        stale.insert(QStringLiteral("action"), QStringLiteral("pcb.route.conflict"));
        stale.insert(QStringLiteral("key"), QString());
        stale.insert(QStringLiteral("status"), QStringLiteral("gap"));
        bindings.append(stale);
        // ... and the ordinary way to refuse a key still works, on a row that has
        // always been implemented.
        QJsonObject refused;
        refused.insert(QStringLiteral("action"), QStringLiteral("pcb.route.corner"));
        refused.insert(QStringLiteral("key"), QString());
        bindings.append(refused);
    }
    const QString path = dir.filePath(QStringLiteral("keymap.json"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        QJsonObject root;
        root.insert(QStringLiteral("version"), 2);
        root.insert(QStringLiteral("bindings"), bindings);
        f.write(QJsonDocument(root).toJson());
    }

    Keymap map = Keymap::builtin();
    map.loadFile(path);
    // The implemented row kept the chord the table ships ...
    const KeyBinding* conflict = map.find(QStringLiteral("pcb.route.conflict"));
    REQUIRE(conflict);
    CHECK(conflict->chord == QLatin1String("Shift+R"));
    CHECK(map.byChord(QStringLiteral("Shift+R")) == conflict);
    // ... while a real request to unbind an implemented row was honoured.
    CHECK(map.find(QStringLiteral("pcb.route.corner"))->chord.isEmpty());
    Keymap::setActivePath(QString());
}

TEST_CASE("conflict: the mode is an option, a keyword and Shift+R", "[pcb][c1][cmd]")
{
    Keymap::setActivePath(QString()); // the built-in table only
    const Keymap map = Keymap::builtin();
    const KeyBinding* b = map.find(QStringLiteral("pcb.route.conflict"));
    REQUIRE(b);
    // The key that KEYMAP.md used to list as a GAP is now an implementation.
    CHECK(b->status == KeyStatus::Implemented);
    CHECK(b->chord == QLatin1String("Shift+R"));
    CHECK(b->altiumChord == QLatin1String("Shift+R"));
    CHECK(b->scope == KeyScope::Route);
    CHECK(map.byChord(QStringLiteral("Shift+R")) == b);

    // The cycle is Altium's order with CROSS added after PushAndShove — the two
    // steps a hand has already learned (Stop → Walkaround → PushAndShove) do not
    // move, and IGNORE stays last before the loop, because it is the only mode
    // that writes a violation (PCB-RT1, contract change documented in DEVLOG).
    CHECK(pcb::nextConflictMode(pcb::ConflictMode::Stop) == pcb::ConflictMode::Walkaround);
    CHECK(pcb::nextConflictMode(pcb::ConflictMode::Walkaround) == pcb::ConflictMode::PushShove);
    CHECK(pcb::nextConflictMode(pcb::ConflictMode::PushShove) == pcb::ConflictMode::Cross);
    CHECK(pcb::nextConflictMode(pcb::ConflictMode::Cross) == pcb::ConflictMode::Ignore);
    CHECK(pcb::nextConflictMode(pcb::ConflictMode::Ignore) == pcb::ConflictMode::Stop);
    pcb::ConflictMode parsed = pcb::ConflictMode::Stop;
    CHECK(pcb::parseConflictMode(QStringLiteral("push&shove"), parsed));
    CHECK(parsed == pcb::ConflictMode::PushShove);
    // The crossing mode answers to the word the gesture has in the trade, and to
    // the two a router's vocabulary offers for it.
    CHECK(pcb::parseConflictMode(QStringLiteral("cross"), parsed));
    CHECK(parsed == pcb::ConflictMode::Cross);
    CHECK(pcb::parseConflictMode(QStringLiteral("ACROSS"), parsed));
    CHECK(parsed == pcb::ConflictMode::Cross);
    CHECK(pcb::conflictModeName(pcb::ConflictMode::Cross) == QLatin1String("CROSS"));
    CHECK(pcb::parseConflictMode(QStringLiteral("nonsense"), parsed) == false);
    CHECK(parsed == pcb::ConflictMode::Cross); // an unknown word changes nothing

    // The inline form: the mode is read, the shove happens, the report says so.
    Rig rig;
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.25, 0.2)));
    {
        OpenTx tx(rig.doc);
        addTrack(rig.doc, Vec2d{-5.0, 0.0}, Vec2d{15.0, 0.0}, 0.25, 1, QStringLiteral("OTHER"));
    }
    rig.run(QStringLiteral("PCBROUTE CONFLICT PUSHSHOVE NET SIG LAYER 1 ANGLE 90 0,0.4 10,0.4"));
    const QString log = rig.log();
    INFO(log.toStdString());
    CHECK(log.contains(QStringLiteral("conflict   PUSHSHOVE")));
    CHECK(log.contains(QStringLiteral("pushed     1 existing track")));

    // The mid-gesture keyword, the way the canvas feeds Shift+R.
    Rig gesture;
    gesture.doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), libraryWith(0.25, 0.2)));
    {
        OpenTx tx(gesture.doc);
        addTrack(gesture.doc, Vec2d{-5.0, 0.0}, Vec2d{15.0, 0.0}, 0.25, 1,
                 QStringLiteral("OTHER"));
    }
    gesture.run(QStringLiteral("PCBROUTE NET SIG LAYER 1 ANGLE 90"), /*strict=*/false);
    gesture.feed(InputValue::makeKeyword(QStringLiteral("CONFLICT")));
    gesture.feed(InputValue::makeText(QStringLiteral("NEXT")));
    CHECK(gesture.log().contains(QStringLiteral("conflict mode WALKAROUND")));
    gesture.feed(InputValue::makeKeyword(QStringLiteral("CONFLICT")));
    gesture.feed(InputValue::makeText(QStringLiteral("NEXT")));
    CHECK(gesture.log().contains(QStringLiteral("conflict mode PUSHSHOVE")));
    // Setting a mode by name is the same path, without a cycle.
    gesture.feed(InputValue::makeKeyword(QStringLiteral("CONFLICT")));
    gesture.feed(InputValue::makeText(QStringLiteral("STOP")));
    CHECK(gesture.log().contains(QStringLiteral("conflict mode STOP")));
    // ... and the prompt is what `query ui` publishes, so the mode is readable
    // from outside the window.
    gesture.feed(InputValue::makeKeyword(QStringLiteral("CONFLICT")));
    const CommandProcessor::Result cycled =
        gesture.feed(InputValue::makeText(QStringLiteral("NEXT")));
    const QString prompt = cycled.prompt;
    INFO(prompt.toStdString());
    CHECK(prompt.contains(QStringLiteral("conflict WALKAROUND")));
}

// ------------------------------------------------------------- the real board

TEST_CASE("conflict on S5M0PCBA1: STOP refuses, PUSHSHOVE displaces a real track, DRC 0",
          "[pcb][c1][board]")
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
    // this case proves the push-and-shove mechanism, so the pours leave the fixture first.
    REQUIRE(removePours(doc) > 0);

    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    const QString digestBefore = queryjson::documentDigest(doc);

    // A REAL site: a straight track of the board, and a candidate of another net
    // laid beside it, shorter than it, at a distance that breaks the rule. The
    // search is deterministic (draw order, then both sides), and the case fails
    // loudly if the board offers no such site — it does not silently pass.
    struct Site {
        EntityId obstacle = kInvalidEntityId;
        QString obstacleNet;
        QString candidateNet;
        Vec2d a, b; // the candidate, as asked
        double width = 0.0;
    };
    Site site;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        const int layer = x.value(QStringLiteral("pcb.layer")).toInt(0);
        if (layer != 1)
            continue;
        const auto* p = dynamic_cast<const PolylineEntity*>(e);
        if (!p || p->vertices().size() != 2 || p->isClosed())
            continue;
        const Vec2d ta = p->vertices()[0].pos, tb = p->vertices()[1].pos;
        const double tlen = (tb - ta).length();
        if (tlen < 6.0)
            continue;
        const QString otherNet = x.value(QStringLiteral("pcb.net")).toString();
        if (otherNet.isEmpty())
            continue;
        const Vec2d u = (tb - ta).normalized();
        const Vec2d n = u.perp();
        const double wTrack = p->width() > 0.0 ? p->width() : 0.2;
        // The middle half of the obstacle, offset by a distance that leaves less
        // than the 0.2 mm the S5 rules ask for.
        const Vec2d midA = ta + u * (tlen * 0.25);
        const Vec2d midB = ta + u * (tlen * 0.75);
        for (const double side : {1.0, -1.0}) {
            const double offset = wTrack / 2.0 + 0.1 + 0.1; // = 0.1 mm of clearance
            const Vec2d off = n * (side * offset);
            pcb::RouteRequest probe;
            probe.net = QStringLiteral("NetD10_1");
            if (probe.net == otherNet)
                continue;
            probe.layer = 1;
            probe.points = {{midA + off, 0}, {midB + off, 0}};
            const pcb::ClearanceProbe pr =
                pcb::probeSegment(doc, probe.points[0].pos, probe.points[1].pos, 0.2, probe.net,
                                  1, classes, lib, matrix);
            if (!(pr.measured && pr.margin < -1e-5))
                continue;
            if (pr.netB != otherNet)
                continue; // something else is closer: not the site we want
            site.obstacle = id;
            site.obstacleNet = otherNet;
            site.candidateNet = probe.net;
            site.a = probe.points[0].pos;
            site.b = probe.points[1].pos;
            site.width = 0.2;
            break;
        }
        if (site.obstacle != kInvalidEntityId)
            break;
    }
    REQUIRE(site.obstacle != kInvalidEntityId);
    INFO("obstacle net " << site.obstacleNet.toStdString() << " candidate net "
                         << site.candidateNet.toStdString() << " from (" << site.a.x << ","
                         << site.a.y << ") to (" << site.b.x << "," << site.b.y << ")");

    pcb::RouteRequest req;
    req.net = site.candidateNet;
    req.layer = 1;
    req.width = site.width;
    req.angle = 90;
    req.points = {{site.a, 0}, {site.b, 0}};

    // ---- STOP: refused, digest unchanged (the historic behaviour, on a real board)
    req.conflict = pcb::ConflictMode::Stop;
    pcb::RouteReport stopRep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        stopRep = pcb::traceRoute(doc, req, classes, lib, matrix);
        if (stopRep.segments > 0)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(stopRep.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK_FALSE(stopRep.ok);
    CHECK(stopRep.segments == 0);
    CHECK(queryjson::documentDigest(doc) == digestBefore);

    // ---- PUSHSHOVE: the real track moves, the rule check stays clean
    req.conflict = pcb::ConflictMode::PushShove;
    pcb::RouteReport pushRep;
    QString obstacleBefore;
    {
        const auto* p = asPoly(doc, site.obstacle);
        REQUIRE(p);
        obstacleBefore = vertsDigest(doc, site.obstacle);
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        pushRep = pcb::traceRoute(doc, req, classes, lib, matrix);
        REQUIRE(pushRep.ok);
        tx.commit();
    }
    INFO(pushRep.messages.join(QStringLiteral(" | ")).toStdString());
    CHECK(pushRep.segments == 1);
    CHECK(pushRep.shoved >= 1);
    CHECK(vertsDigest(doc, site.obstacle) != obstacleBefore); // it MOVED
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    INFO(pcb::drcToText(drcAfter, QStringLiteral("S5M0PCBA1 after the shove")).toStdString());
    CHECK(drcAfter.totalViolations() == drcBefore.totalViolations());
    CHECK(drcAfter.clearanceViolations == 0);

    // ---- ONE undo: the hop and the displacement go back together
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    CHECK(vertsDigest(doc, site.obstacle) == obstacleBefore);
}
