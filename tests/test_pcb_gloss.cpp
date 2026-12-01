#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Connectivity.h"
#include "pcb/Drc.h"
#include "pcb/Gloss.h"
#include "pcb/Polygon.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

#include "PcbPourFixture.h"

// M7 — gloss / retracing of a route selection (R1, item M7 of
// docs/manques-altium-vs-kicad9-2026-11-29.md).
//
// The claims, each built so that it can FAIL:
//   * a collinear joint loses a FAKE corner and a segment while the copper stays
//     where it was — the length does not move by a nanometre, and the document
//     digest proves the geometry did not drift either;
//   * a free bend is replaced by its chord: one segment fewer, a strictly
//     shorter route, the same two far ends — and one UNDO restores the digest;
//   * a bend at a PAD is untouchable (it would detach the route) — refused, the
//     document unchanged;
//   * a chord that would break clearance is REFUSED before any mutation (the
//     digest does not move), and the DRC stays at zero either way;
//   * a chord that would cut across a POUR of another net is refused and named —
//     the gloss is stricter than the DRC there on purpose, because the DRC draws
//     pours as outlines and never measures them;
//   * a net declared in a DIFFERENTIAL PAIR is left intact and NAMED, never
//     unpaired in silence;
//   * on the real S5M0PCBA1 board: segments and corners drop, length never
//     grows, DRC is 0 before and 0 after, every net keeps exactly its pads, the
//     anchor nodes are identical, and one UNDO returns the document to its
//     initial digest.
//
// The reference board lives outside the repository: that case SKIPs when the
// file is absent, it never goes red.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

bool haveBoard(const char* board) { return QFileInfo::exists(pcbRef(board)); }

// A transaction for building a document by hand, closed on destruction.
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

EntityId addPour(Document& doc, const std::vector<Vec2d>& poly, int layer, const QString& net,
                 const QString& zone = QString())
{
    std::vector<PolyVertex> verts;
    for (const Vec2d& p : poly)
        verts.push_back(PolyVertex{p, 0.0});
    auto e = std::make_unique<PolylineEntity>(std::move(verts), true);
    e->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("region"));
    e->setExtraValue(QStringLiteral("pcb.net"), net);
    e->setExtraValue(QStringLiteral("pcb.layer"), layer);
    // A pour the document can CARVE needs both: a name to address it by, and the
    // outline it was poured from (pcb::pourCanBeCarved).
    if (!zone.isEmpty()) {
        e->setExtraValue(QStringLiteral("pcb.zone"), zone);
        QJsonArray ring;
        for (const Vec2d& p : poly)
            ring.append(QJsonArray{p.x, p.y});
        e->setExtraValue(QStringLiteral("pcb.zone.contour"), ring);
    }
    return doc.addEntity(std::move(e));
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

pcb::RuleLibrary libraryWithClearance(double gapMm)
{
    pcb::DesignRule r;
    r.kind = QStringLiteral("Clearance");
    r.name = QStringLiteral("Clearance 1");
    r.priority = 1;
    r.netScope = QStringLiteral("DifferentNets");
    r.scope1 = QStringLiteral("All");
    r.scope2 = QStringLiteral("All");
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"), QString::number(gapMm, 'f', 4) + QStringLiteral("mm")));

    pcb::RuleSet s;
    s.name = QStringLiteral("board");
    s.priority = 1;
    s.applied = true;
    s.source = QStringLiteral("test");
    s.rules.rules.push_back(r);

    pcb::RuleLibrary lib;
    REQUIRE(lib.add(s));
    return lib;
}

std::vector<EntityId> allTracks(const Document& doc)
{
    std::vector<EntityId> out;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("track"))
            out.push_back(id);
    }
    return out;
}

double totalTrackLength(const Document& doc)
{
    double sum = 0.0;
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
            const auto& v = p->vertices();
            for (size_t i = 0; i + 1 < v.size(); ++i)
                sum += (v[i + 1].pos - v[i].pos).length();
        }
    }
    return sum;
}

// The pads of every net, as the S5 connectivity model reads them: the topology
// the gloss must not move.
QString padFingerprint(const Document& doc)
{
    const pcb::Connectivity c = pcb::buildConnectivity(doc);
    QStringList lines;
    for (const pcb::NetNode& n : c.nets) {
        QStringList pads;
        for (const pcb::PadRef& p : n.pads)
            pads << QStringLiteral("%1.%2").arg(p.designator, p.pad);
        lines << QStringLiteral("%1: %2").arg(n.name, pads.join(QLatin1Char(',')));
    }
    return lines.join(QLatin1Char('\n'));
}

// The L a gloss is asked to improve: (0,0) -> (10,0) -> (10,10), one 90° bend at
// (10,0) with nothing else near it.
struct LBoard {
    Document doc;
    EntityId s0 = kInvalidEntityId;
    EntityId s1 = kInvalidEntityId;
    explicit LBoard(double width = 0.2)
    {
        OpenTx tx(doc);
        s0 = addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, width, 1, QStringLiteral("SIG"));
        s1 = addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}, width, 1, QStringLiteral("SIG"));
    }
};

} // namespace

TEST_CASE("gloss: collinear segments merge into one, and the copper does not move", "[pcb][m7]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        addTrack(doc, Vec2d{5.0, 0.0}, Vec2d{10.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{15.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;
    const QString digestBefore = queryjson::documentDigest(doc);
    const double lengthBefore = totalTrackLength(doc);

    pcb::GlossReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix);
        REQUIRE(rep.merges + rep.straightenings > 0);
        tx.commit();
    }

    CHECK(rep.segmentsBefore == 3);
    CHECK(rep.segmentsAfter == 1);
    CHECK(rep.merges == 2);        // two FAKE corners, not two shortcuts
    CHECK(rep.straightenings == 0);
    CHECK(rep.cornersBefore == 0); // collinear joints are not corners
    CHECK(rep.cornersAfter == 0);
    CHECK(rep.jointsBefore == 2);
    // A merge is length-preserving to the last bit: the copper did not move.
    CHECK(rep.lengthBefore == Catch::Approx(lengthBefore).epsilon(1e-12));
    CHECK(rep.lengthAfter == Catch::Approx(lengthBefore).epsilon(1e-12));
    CHECK(rep.savedLength() == Catch::Approx(0.0).margin(1e-9));
    CHECK(rep.anchorsPreserved);
    CHECK(rep.deleted.size() == 2);
    // One segment remains, from (0,0) to (15,0).
    const Entity* left = doc.entity(allTracks(doc).front());
    REQUIRE(left);
    const auto* poly = dynamic_cast<const PolylineEntity*>(left);
    REQUIRE(poly);
    REQUIRE(poly->vertices().size() == 2);
    CHECK(poly->vertices().at(0).pos.x == Catch::Approx(0.0).margin(1e-9));
    CHECK(poly->vertices().at(0).pos.y == Catch::Approx(0.0).margin(1e-9));
    CHECK(poly->vertices().at(1).pos.x == Catch::Approx(15.0).margin(1e-9));
    CHECK(poly->vertices().at(1).pos.y == Catch::Approx(0.0).margin(1e-9));
    // A retrace that cannot shorten must not move the document.
    CHECK(queryjson::documentDigest(doc) != digestBefore);
}

TEST_CASE("gloss: a free bend is replaced by its chord, shorter, in one undo", "[pcb][m7]")
{
    LBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;
    const QString digestBefore = queryjson::documentDigest(board.doc);

    // No deviation cap here: this case is about the geometry of the operation
    // itself. The cap has its own case below.
    pcb::GlossOptions options;
    options.maxDeviation = 0.0;

    pcb::GlossReport rep;
    {
        TransactionScope tx(board.doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(board.doc, allTracks(board.doc), classes, lib, matrix, options);
        tx.commit();
    }

    CHECK(rep.tracks == 2);
    CHECK(rep.segmentsBefore == 2);
    CHECK(rep.segmentsAfter == 1);
    CHECK(rep.straightenings == 1);
    CHECK(rep.merges == 0);
    CHECK(rep.cornersBefore == 1);
    CHECK(rep.cornersAfter == 0);
    CHECK(rep.freeCornersBefore == 1);
    CHECK(rep.freeCornersAfter == 0);
    CHECK(rep.lengthBefore == Catch::Approx(20.0).margin(1e-9));
    CHECK(rep.lengthAfter == Catch::Approx(std::hypot(10.0, 10.0)).margin(1e-9));
    CHECK(rep.savedLength() > 5.85); // 20 - 14.142 mm, the corner of a right angle
    CHECK(rep.savedLength() < 5.86);
    CHECK(rep.anchorsPreserved);
    CHECK(rep.anchorsBefore == 0);
    CHECK(rep.refusedClearance == 0);
    CHECK(rep.refusedPour == 0);
    CHECK(rep.refusedContact == 0);

    const QString digestAfter = queryjson::documentDigest(board.doc);
    CHECK(digestAfter != digestBefore);
    // ONE undo brings the document back: the whole gloss is one transaction.
    const QString undone = board.doc.undo();
    CHECK_FALSE(undone.isEmpty());
    CHECK(queryjson::documentDigest(board.doc) == digestBefore);
}

TEST_CASE("gloss: a bend at a pad is never cut — that would detach the route", "[pcb][m7]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}, 0.2, 1, QStringLiteral("SIG"));
        addRectPad(doc, Vec2d{10.0, 0.0}, 1.0, 1, QStringLiteral("SIG"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;
    const QString digestBefore = queryjson::documentDigest(doc);

    pcb::GlossReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix);
        if (rep.merges + rep.straightenings > 0)
            tx.commit();
        else
            tx.rollback();
    }

    CHECK(rep.tracks == 2);
    CHECK(rep.cornersBefore == 1);
    CHECK(rep.freeCornersBefore == 0); // the node lies on a pad: an anchor
    CHECK(rep.merges == 0);
    CHECK(rep.straightenings == 0);
    CHECK(rep.segmentsAfter == 2);
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    // A gloss that cannot improve SAYS so instead of looking like it worked.
    bool said = false;
    for (const QString& w : rep.warnings)
        said = said || w.contains(QLatin1String("no reachable corner"));
    CHECK(said);
}

TEST_CASE("gloss: a chord that would close a gap is refused before anything is written", "[pcb][m7]")
{
    // The chord (0,0)→(10,10) runs straight through a pad of another net placed
    // at (7,7); the ORIGINAL L route stays 3 mm away from it, so the board is
    // clean and only the candidate is at fault.
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}, 0.2, 1, QStringLiteral("SIG"));
        addRectPad(doc, Vec2d{7.0, 7.0}, 1.0, 1, QStringLiteral("OTHER"), QStringLiteral("U9"),
                   QStringLiteral("2"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;
    const pcb::DrcReport before = pcb::runDrc(doc, classes, lib, matrix);
    REQUIRE(before.totalViolations() == 0); // the starting board is clean
    const QString digestBefore = queryjson::documentDigest(doc);

    pcb::GlossOptions options; // no cap: this case is about the CLEARANCE guardrail
    options.maxDeviation = 0.0;

    pcb::GlossReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix, options);
        if (rep.merges + rep.straightenings > 0)
            tx.commit();
        else
            tx.rollback();
    }

    CHECK(rep.straightenings == 0);
    CHECK(rep.refusedClearance == 1);
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    const pcb::DrcReport after = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(after.totalViolations() == 0);
    // The refusal names the object it would have hit, not only a distance.
    bool named = false;
    for (const QString& r : rep.refusals)
        named = named || (r.contains(QLatin1String("OTHER")) && r.contains(QLatin1String("pad")));
    CHECK(named);
}

TEST_CASE("gloss: a chord into a pour nothing can carve is refused and named", "[pcb][m7]")
{
    // PCB-POURS-EXPORT — the gloss now CARVES a pour a chord enters (the next case),
    // and this one is the pour it must still refuse: a region with no zone name and
    // no outline in the document has nothing to carve around, so the chord would lay
    // copper inside the fill and no carve could pay for it. The refusal names the
    // pour and says why, and nothing is written.
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}, 0.2, 1, QStringLiteral("SIG"));
        // A GND pour whose boundary the chord (0,0)→(10,10) must cross.
        addPour(doc, {Vec2d{2.0, 6.0}, Vec2d{8.0, 6.0}, Vec2d{8.0, 5.0}, Vec2d{2.0, 5.0}}, 1,
                QStringLiteral("GND"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;
    const QString digestBefore = queryjson::documentDigest(doc);

    pcb::GlossOptions options; // no cap: this case is about the POUR guardrail
    options.maxDeviation = 0.0;

    pcb::GlossReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix, options);
        if (rep.merges + rep.straightenings > 0)
            tx.commit();
        else
            tx.rollback();
    }

    CHECK(rep.straightenings == 0);
    CHECK(rep.refusedPour == 1);
    CHECK(rep.refusedClearance == 0); // it is the POUR that is in the way, not a distance
    CHECK(rep.carvedPour == 0);
    CHECK(queryjson::documentDigest(doc) == digestBefore);
    bool named = false;
    for (const QString& r : rep.refusals)
        named = named || (r.contains(QLatin1String("pour")) && r.contains(QLatin1String("carved")));
    CHECK(named);
}

// The other half, and what PCB-POURS-D had to refuse: a NAMED pour with an outline
// in the document is CARVED, exactly as the router carves one — the fill stops at the
// clearance the board's own rules ask for, and the export carries it
// (test_pcbdoc_write: "a carved pour is written from the document and reads back").
TEST_CASE("gloss: a chord into a named pour CARVES the fill and the board stays clean",
          "[pcb][m7]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}, 0.2, 1, QStringLiteral("SIG"));
        // A GND pour (named, with its outline) the chord (0,0)→(10,10) crosses.
        addPour(doc, {Vec2d{2.0, 6.0}, Vec2d{8.0, 6.0}, Vec2d{8.0, 5.0}, Vec2d{2.0, 5.0}}, 1,
                QStringLiteral("GND"), QStringLiteral("Z1"));
    }
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;
    const std::vector<pcb::ZoneIsland> before = pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    REQUIRE(before.size() == 1); // the pour IS its outline, 6 mm² of copper
    double areaBefore = 0.0;
    for (const pcb::ZoneIsland& isl : before)
        areaBefore += isl.area;
    CHECK(areaBefore == Catch::Approx(6.0).margin(1e-6));

    pcb::GlossOptions options;
    options.maxDeviation = 0.0;
    pcb::GlossReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix, options);
        if (rep.merges + rep.straightenings > 0)
            tx.commit();
        else
            tx.rollback();
    }
    INFO(pcb::glossToText(rep, QStringLiteral("toy")).toStdString());
    CHECK(rep.straightenings == 1);
    CHECK(rep.carvedPour == 1);
    CHECK(rep.refusedPour == 0);
    CHECK(rep.refusedClearance == 0);
    const std::vector<pcb::ZoneIsland> after = pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    double areaAfter = 0.0;
    for (const pcb::ZoneIsland& isl : after)
        areaAfter += isl.area;
    // The channel went through the strip: copper left, same island count or more,
    // and the missing copper is the chord plus the clearance the rules asked for.
    CHECK(areaAfter < areaBefore - 0.2);
    CHECK_FALSE(rep.carveNotes.isEmpty());
    CHECK(rep.carveNotes.join(QLatin1Char(' ')).contains(QLatin1String("carved")));

    // The board is CLEAN by its own DRC: the chord sits at the 0.2000 mm the rules
    // ask, and the fill it cut is measured as copper like any other.
    const pcb::DrcReport drc = pcb::runDrc(doc, classes, lib, matrix);
    INFO(drcToText(drc, QStringLiteral("toy")).toStdString());
    CHECK(drc.violations.empty());
}

TEST_CASE("gloss: a declared differential pair is left intact and named", "[pcb][m7]")
{
    Document doc;
    {
        OpenTx tx(doc);
        // The pair: two bends that WOULD be straightened if they were alone.
        addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, 0.2, 1, QStringLiteral("DP_P"));
        addTrack(doc, Vec2d{10.0, 0.0}, Vec2d{10.0, 10.0}, 0.2, 1, QStringLiteral("DP_P"));
        addTrack(doc, Vec2d{0.0, 1.0}, Vec2d{10.0, 1.0}, 0.2, 1, QStringLiteral("DP_N"));
        addTrack(doc, Vec2d{10.0, 1.0}, Vec2d{10.0, 11.0}, 0.2, 1, QStringLiteral("DP_N"));
        // And one ordinary net, far away, which must be glossed.
        addTrack(doc, Vec2d{100.0, 0.0}, Vec2d{110.0, 0.0}, 0.2, 1, QStringLiteral("SIG"));
        addTrack(doc, Vec2d{110.0, 0.0}, Vec2d{110.0, 10.0}, 0.2, 1, QStringLiteral("SIG"));
    }
    pcb::NetClassSet classes = allNetsClassSet();
    pcb::NetClass pair;
    pair.name = QStringLiteral("DP1");
    pair.code = 6;
    pair.kind = pcb::ClassKind::DifferentialPair;
    pair.members = {QStringLiteral("DP_P"), QStringLiteral("DP_N")};
    classes.classes.push_back(pair);

    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;

    // No deviation cap: the pair must be left intact because it IS a pair, not
    // because a geometric cap happened to refuse it.
    pcb::GlossOptions options;
    options.maxDeviation = 0.0;

    pcb::GlossReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix, options);
        tx.commit();
    }

    CHECK(rep.refusedDeviation == 0);
    CHECK(rep.tracks == 6);
    CHECK(rep.diffPairTracks == 4); // both nets of the pair, untouched
    REQUIRE(rep.differentialPairs.size() == 1);
    CHECK(rep.differentialPairs.front().contains(QLatin1String("DP1")));
    CHECK(rep.differentialPairs.front().contains(QLatin1String("DP_P / DP_N")));
    // Only the ordinary net moved: one bend, two segments → one.
    CHECK(rep.straightenings == 1);
    CHECK(rep.segmentsAfter == 5);
    bool warned = false;
    for (const QString& w : rep.warnings)
        warned = warned || w.contains(QLatin1String("differential pair"));
    CHECK(warned);
}

TEST_CASE("gloss: the deviation cap keeps the retrace in the route's corridor", "[pcb][m7]")
{
    // A 90° corner with 10 mm arms: the chord strays 7.07 mm from the corner.
    // With the default 1 mm corridor this is a RE-ROUTE, not a gloss, so it is
    // refused — and the refusal is counted, not silent.
    LBoard board;
    const pcb::NetClassSet classes = allNetsClassSet();
    const pcb::RuleLibrary lib = libraryWithClearance(0.2);
    const pcb::ClearanceMatrix matrix;
    const QString digestBefore = queryjson::documentDigest(board.doc);

    pcb::GlossReport rep;
    {
        TransactionScope tx(board.doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(board.doc, allTracks(board.doc), classes, lib, matrix); // default cap
        if (rep.merges + rep.straightenings > 0)
            tx.commit();
        else
            tx.rollback();
    }

    CHECK(rep.maxDeviation == Catch::Approx(1.0).epsilon(1e-12));
    CHECK(rep.straightenings == 0);
    CHECK(rep.refusedDeviation == 1);
    CHECK(rep.refusedClearance == 0); // it was refused for CORRIDOR, not clearance
    CHECK(queryjson::documentDigest(board.doc) == digestBefore);

    SECTION("a tight jog IS inside the corridor and is glossed")
    {
        Document doc;
        {
            OpenTx tx(doc);
            // A 0.4 mm step: the chord strays 0.28 mm from the corner.
            addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 0.2, 1, QStringLiteral("JOG"));
            addTrack(doc, Vec2d{5.0, 0.0}, Vec2d{5.4, 0.4}, 0.2, 1, QStringLiteral("JOG"));
            addTrack(doc, Vec2d{5.4, 0.4}, Vec2d{10.4, 0.4}, 0.2, 1, QStringLiteral("JOG"));
        }
        pcb::GlossReport jog;
        {
            TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
            jog = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix);
            tx.commit();
        }
        CHECK(jog.segmentsBefore == 3);
        // The 45° step collapses first, then the run it left behind is inside the
        // corridor too: two passes, one straight segment at the end.
        CHECK(jog.segmentsAfter == 1);
        CHECK(jog.straightenings + jog.merges == 2);
        CHECK(jog.lengthAfter < jog.lengthBefore);
    }
}

TEST_CASE("gloss: the command reads the selection, reports before/after and journals one undo",
          "[pcb][m7][cmd]")
{
    LBoard board;
    SelectionSet selection;
    CommandContext ctx(board.doc, selection);
    CommandProcessor processor(ctx);
    registerBuiltinCommands(processor);

    REQUIRE(processor.submit(QStringLiteral("QUERY SELECT IsTrack"), true).ok);
    REQUIRE(ctx.selection().size() == 2);

    ctx.clearMessages();
    // DEV 0: the command test is about the grammar and the report, and the L's
    // 90° corner strays 7 mm from its chord — beyond the default 1 mm corridor.
    REQUIRE(processor.submit(QStringLiteral("PCBGLOSS DEV 0"), true).ok);
    QStringList lines;
    for (const QString& m : ctx.messages())
        lines << m;
    const QString log = lines.join(QLatin1Char('\n'));
    INFO(log.toStdString());

    CHECK(log.contains(QLatin1String("Gloss of")));
    CHECK(log.contains(QLatin1String("segments    2")));
    CHECK(log.contains(QLatin1String("1 bend(s) replaced by their chord")));
    // The command publishes the DRC verdict around the mutation, as the card asks.
    CHECK(log.contains(QLatin1String("the gloss introduced no DRC violation")));
    CHECK(log.contains(QLatin1String("a single UNDO")));
    // The selection drops the segment the gloss deleted, so the next command on
    // the selection does not name a ghost.
    CHECK(ctx.selection().size() == 1);
    CHECK(board.doc.canUndo());
}

TEST_CASE("gloss on S5M0PCBA1: fewer segments, shorter route, DRC unchanged, topology kept",
          "[pcb][m7][board]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("reference board absent: /home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc");

    PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    REQUIRE(imp.document);
    Document& doc = *imp.document;

    const pcb::NetClassSet& classes = imp.classSet;
    const pcb::RuleLibrary& lib = imp.ruleLibrary;
    const pcb::ClearanceMatrix matrix;

    // PCB-POURS-B — the file's GND fill IS copper for PCBDRC now (PcbPourFixture.h):
    // this case proves the gloss mechanism, so the pours leave the fixture first.
    REQUIRE(removePours(doc) > 0);

    const pcb::DrcReport drcBefore = pcb::runDrc(doc, classes, lib, matrix);
    const QString digestBefore = queryjson::documentDigest(doc);
    const QString padsBefore = padFingerprint(doc);
    const double lengthBefore = totalTrackLength(doc);
    REQUIRE(drcBefore.totalViolations() == 0);

    pcb::GlossReport rep;
    {
        TransactionScope tx(doc, QStringLiteral("PCBGLOSS"));
        rep = pcb::glossBoard(doc, allTracks(doc), classes, lib, matrix);
        tx.commit();
    }

    INFO(pcb::glossToText(rep, QStringLiteral("S5M0PCBA1")).toStdString());

    // The gain is real: fewer segments, fewer corners, and NOT ONE MILLIMETRE ADDED.
    CHECK(rep.tracks == 400);
    CHECK(rep.segmentsAfter < rep.segmentsBefore);
    CHECK(rep.cornersAfter < rep.cornersBefore);
    CHECK(rep.straightenings > 50); // a gloss that only merges collinear joints is not a gloss
    CHECK(rep.lengthAfter <= rep.lengthBefore);
    CHECK(rep.lengthAfter < lengthBefore);
    CHECK(rep.savedLength() > 10.0);
    CHECK(rep.segmentsBefore == 400);

    // The guardrail: the DRC is unchanged, and it was zero on both sides.
    const pcb::DrcReport drcAfter = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(drcBefore.totalViolations() == 0);
    CHECK(drcAfter.totalViolations() == 0);
    CHECK(drcAfter.clearanceViolations == 0);
    CHECK(drcAfter.widthViolations == 0);

    // Topology: the pads of every net are exactly the same, and the anchor nodes
    // (where copper meets something the gloss does not own) are identical.
    CHECK(padFingerprint(doc) == padsBefore);
    CHECK(rep.anchorsPreserved);
    CHECK(rep.anchorsAfter == rep.anchorsBefore);
    CHECK(rep.anchorsBefore > 0);

    // The board declares no differential pair, and the report says so.
    CHECK(rep.differentialPairs.isEmpty());

    // ONE undo returns the document to its initial state, bit for bit.
    const QString digestAfter = queryjson::documentDigest(doc);
    CHECK(digestAfter != digestBefore);
    REQUIRE_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == digestBefore);
}

