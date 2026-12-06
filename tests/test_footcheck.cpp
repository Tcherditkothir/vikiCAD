#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <memory>
#include <vector>

#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QTemporaryDir>

#include "cmd/CommandProcessor.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "pcb/Footcheck.h"
#include "pcb/FootprintLib.h"

// LIB-6 — FOOTCHECK, the control a footprint passes before it may enter a board.
//
// What is pinned here, and why it is a control and not a formality:
//  * the SHIPPED footprints pass, with their measured numbers quoted (R_0603's
//    pads are 0.850 mm apart, SOT23's courtyard is EXACTLY its pads' extent —
//    the case that decides the measurement tolerance);
//  * each of the five checks REFUSES ITS OWN FAULT, and only its own: the
//    fixture is one good footprint, then five single-fault variants;
//  * a footprint carrying all five faults fails all five, and every line names
//    the footprint, the pad, the measured value and the threshold;
//  * the report is REPRODUCIBLE: two runs print the same lines in the same
//    order;
//  * the DRILL travels from the .vkd to the check (`pcb.hole`), so the control
//    can refuse a pad narrower than its own hole — the prerequisite the card
//    names.

using namespace viki;
using Catch::Approx;

namespace {

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Rig() { registerBuiltinCommands(processor); }

    CommandProcessor::Result run(const QString& s) { return processor.submit(s, true); }
    QString joinedMessages() const
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out.join(QLatin1Char('\n'));
    }
};

// VIKICAD_FOOTPRINTS for the duration of a case: the commands scan the library,
// and a fixture must never be confused with the shipped one.
struct LibraryRoot {
    QByteArray old;
    bool had = false;
    explicit LibraryRoot(const QString& dir)
    {
        old = qgetenv("VIKICAD_FOOTPRINTS");
        had = !old.isEmpty();
        qputenv("VIKICAD_FOOTPRINTS", dir.toLocal8Bit());
    }
    ~LibraryRoot()
    {
        if (had)
            qputenv("VIKICAD_FOOTPRINTS", old);
        else
            qunsetenv("VIKICAD_FOOTPRINTS");
    }
};

pcb::FootprintPad padOf(const QString& designator, const Vec2d& centre, double w, double h,
                        double holeMm = 0.0, int layer = 1)
{
    pcb::FootprintPad p;
    p.designator = designator;
    p.centre = centre;
    p.shape = pcb::PadShape::Rect;
    p.size = pcb::PadSize{w, h};
    p.layer = layer;
    p.holeMm = holeMm;
    return p;
}

// THE GOOD FOOTPRINT the fault sections are built from: two 0.5 x 0.5 mm pads,
// 1.500 mm apart edge to edge, inside a 3.0 x 2.0 mm courtyard, pad '1' once,
// declared height 1.0 mm.
pcb::FootprintDefinition goodDef()
{
    pcb::FootprintDefinition d;
    d.ok = true;
    d.entry.name = QStringLiteral("FIXTURE");
    d.entry.file = QStringLiteral("/nonexistent/FIXTURE.vkd");
    d.entry.heightMm = 1.0;
    d.entry.courtyardW = 3.0;
    d.entry.courtyardH = 2.0;
    d.pads = {padOf(QStringLiteral("1"), Vec2d{-1.0, 0.0}, 0.5, 0.5),
              padOf(QStringLiteral("2"), Vec2d{1.0, 0.0}, 0.5, 0.5)};
    d.entities = 2;
    return d;
}

pcb::FootcheckOptions options(double clearanceMm = 0.2)
{
    pcb::FootcheckOptions o;
    o.haveClearance = true;
    o.clearanceMm = clearanceMm;
    o.clearanceSource = QStringLiteral("CLEARANCE %1 mm from the command line")
                            .arg(clearanceMm, 0, 'f', 4);
    return o;
}

const pcb::FootcheckCheck* check(const pcb::FootcheckReport& r, pcb::FootcheckId id)
{
    return pcb::footcheckCheck(r, id);
}

void requireOnlyFault(const pcb::FootcheckReport& r, pcb::FootcheckId which)
{
    REQUIRE(r.loaded);
    INFO(pcb::footcheckToText(r).toStdString());
    REQUIRE(r.failed() == 1);
    for (const pcb::FootcheckCheck& c : r.checks) {
        if (c.id == which)
            CHECK(c.verdict == pcb::FootcheckVerdict::Fail);
        else
            CHECK(c.verdict != pcb::FootcheckVerdict::Fail);
    }
}

} // namespace

TEST_CASE("footcheck: the shipped R_0603 passes every check that applies to it", "[footcheck]")
{
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    const pcb::FootprintEntry* e = pcb::findFootprint(lib, QStringLiteral("R_0603"));
    REQUIRE(e != nullptr);
    const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
    REQUIRE(def.ok);

    const pcb::FootcheckReport r =
        pcb::checkFootprint(def, options(0.254), pcb::FootcheckModel{});
    const QString text = pcb::footcheckToText(r);
    INFO(text.toStdString());

    // The header states the per-verdict counters: no "OK" hides a partial run.
    CHECK(text.startsWith(QStringLiteral("FOOTCHECK R_0603 — 2 pad(s), 5 check(s): 3 passed, "
                                         "0 failed, 2 not judged — ACCEPTED (2 check(s) not "
                                         "judged)")));
    CHECK(r.accepted());
    CHECK(r.failed() == 0);
    CHECK(r.notJudged() == 2); // hole (surface mount) and height (no 3D model)

    // clearance: 1.65 mm pitch - 0.80 mm pad = 0.850 mm, measured, not read.
    const pcb::FootcheckCheck* cl = check(r, pcb::FootcheckId::Clearance);
    REQUIRE(cl != nullptr);
    CHECK(cl->verdict == pcb::FootcheckVerdict::Pass);
    CHECK(cl->measured == 1);
    CHECK(cl->summary.contains(QStringLiteral("smallest 0.850 mm")));
    CHECK(cl->summary.contains(QStringLiteral(">= 0.2540 mm")));

    // courtyard: 3.10 x 1.60 around pads whose extents leave 0.325 mm.
    const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
    REQUIRE(cy != nullptr);
    CHECK(cy->verdict == pcb::FootcheckVerdict::Pass);
    CHECK(cy->summary.contains(QStringLiteral("3.100 x 1.600 mm")));
    CHECK(cy->summary.contains(QStringLiteral("tightest margin 0.325 mm")));

    CHECK(check(r, pcb::FootcheckId::Pad1)->verdict == pcb::FootcheckVerdict::Pass);
    CHECK(check(r, pcb::FootcheckId::Hole)->verdict == pcb::FootcheckVerdict::NotJudged);
    CHECK(check(r, pcb::FootcheckId::Height)->verdict == pcb::FootcheckVerdict::NotJudged);
}

// LIB-10 — THE COURTYARD VERDICT NAMES THE LAYER IT WAS READ FROM. The Altium
// format states no courtyard field: the layer is a vendor convention (Altium's
// own libraries put it on Mechanical 15, UltraLibrarian on 16), so the report
// says which one was read — and, when a fallback happened, which rectangle it
// did NOT use, so a vendor's genuinely too-small courtyard cannot be silenced.
TEST_CASE("footcheck: the courtyard verdict names the layer it was read from", "[footcheck]")
{
    SECTION("the layer read, and the layer a fallback rejected, are both reported")
    {
        pcb::FootprintDefinition d = goodDef();
        d.entry.courtyardX = -1.5; // x[-1.5,1.5] y[-1.0,1.0]
        d.entry.courtyardY = -1.0;
        d.entry.courtyardOrigin = true;
        d.entry.courtyardLayer = QStringLiteral("MECH16");
        d.entry.courtyardRejectedLayer = QStringLiteral("MECH15");
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
        REQUIRE(cy != nullptr);
        CHECK(cy->verdict == pcb::FootcheckVerdict::Pass);
        CHECK(cy->summary.startsWith(QStringLiteral("Mechanical 16, x[-1.500,1.500]")));
        CHECK(cy->summary.contains(QStringLiteral("read on Mechanical 16 (Mechanical 15 does "
                                                  "not contain the pads)")));
    }

    SECTION("a bag written before this card states no layer, and no layer is claimed")
    {
        pcb::FootprintDefinition d = goodDef();
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
        REQUIRE(cy != nullptr);
        CHECK(cy->summary.startsWith(QStringLiteral("3.000 x 2.000 mm")));
        CHECK_FALSE(cy->summary.contains(QStringLiteral("Mechanical")));
        CHECK_FALSE(cy->summary.contains(QStringLiteral("read on")));
    }

    SECTION("a refusal names the layer too")
    {
        pcb::FootprintDefinition d = goodDef();
        d.entry.courtyardW = 1.0; // the pads reach ±1.25 mm
        d.entry.courtyardLayer = QStringLiteral("MECH15");
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
        REQUIRE(cy != nullptr);
        CHECK(cy->verdict == pcb::FootcheckVerdict::Fail);
        CHECK(cy->summary.contains(QStringLiteral("Mechanical 15, 1.000 x 2.000 mm")));
    }
}

TEST_CASE("footcheck: SOT23's courtyard is exactly its pads' extent, and it passes", "[footcheck]")
{
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    const pcb::FootprintDefinition def =
        pcb::loadFootprint(*pcb::findFootprint(lib, QStringLiteral("SOT23")));
    REQUIRE(def.ok);

    const pcb::FootcheckReport r =
        pcb::checkFootprint(def, options(0.254), pcb::FootcheckModel{});
    INFO(pcb::footcheckToText(r).toStdString());
    CHECK(r.failed() == 0);

    // The courtyard is 2.80 x 2.60 and the pads reach exactly +/-1.40 and
    // +/-1.30: containment holds at the measurement tolerance and nowhere else.
    const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
    REQUIRE(cy != nullptr);
    CHECK(cy->verdict == pcb::FootcheckVerdict::Pass);
    CHECK(cy->summary.contains(QStringLiteral("tightest margin 0.000 mm")));

    // The closest pair is pad '1' to pad '2' — 1.90 mm of pitch minus 0.70 mm
    // of pad = 1.200 mm. (The corner pair 1/3 is farther: sqrt(1.60^2 + 0.25^2)
    // = 1.619 mm, so a diagonal measure that forgot the gables would say 1.600.)
    const pcb::FootcheckCheck* cl = check(r, pcb::FootcheckId::Clearance);
    REQUIRE(cl != nullptr);
    CHECK(cl->measured == 3); // 1/2, 1/3, 2/3
    CHECK(cl->summary.contains(QStringLiteral("smallest 1.200 mm between pads '1/2'")));
}

TEST_CASE("footcheck: each control refuses its own fault, and only its own", "[footcheck]")
{
    SECTION("clearance: two pads 0.100 mm apart")
    {
        pcb::FootprintDefinition d = goodDef();
        d.pads[1].centre = Vec2d{-0.4, 0.0}; // gap = 0.100 mm
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        requireOnlyFault(r, pcb::FootcheckId::Clearance);
        const pcb::FootcheckCheck* cl = check(r, pcb::FootcheckId::Clearance);
        REQUIRE(cl->findings.size() == 1);
        CHECK(cl->findings.front().measured == Approx(0.1).margin(1e-9));
        CHECK(cl->findings.front().threshold == Approx(0.2).margin(1e-9));
        CHECK(cl->findings.front().pads == QStringLiteral("1/2"));
        CHECK(cl->findings.front().detail.contains(QStringLiteral("0.100 mm < 0.2000 mm")));
    }

    SECTION("hole: a 0.800 mm drill in a 0.500 mm pad")
    {
        pcb::FootprintDefinition d = goodDef();
        d.pads[1].holeMm = 0.8;
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        requireOnlyFault(r, pcb::FootcheckId::Hole);
        const pcb::FootcheckCheck* h = check(r, pcb::FootcheckId::Hole);
        REQUIRE(h->findings.size() == 1);
        CHECK(h->findings.front().pads == QStringLiteral("2"));
        CHECK(h->findings.front().measured == Approx(0.8).margin(1e-9));
        CHECK(h->findings.front().detail.contains(
            QStringLiteral("hole 0.800 mm > pad 0.500 mm - margin 0.000 mm = 0.500 mm")));
    }

    SECTION("hole: the MARGIN option is what makes a tight pad fail")
    {
        pcb::FootprintDefinition d = goodDef();
        d.pads[0].holeMm = 0.4; // 0.400 <= 0.500: fits
        pcb::FootcheckOptions tight = options();
        tight.holeMarginMm = 0.2; // ... but only 0.100 of ring: refused
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, tight, pcb::FootcheckModel{});
        requireOnlyFault(r, pcb::FootcheckId::Hole);
    }

    SECTION("courtyard: a 1.0 mm rectangle around pads that reach 1.250 mm")
    {
        pcb::FootprintDefinition d = goodDef();
        d.entry.courtyardW = 1.0;
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        requireOnlyFault(r, pcb::FootcheckId::Courtyard);
        const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
        REQUIRE_FALSE(cy->findings.empty());
        CHECK(cy->findings.front().detail.contains(QStringLiteral("outside the courtyard")));
        CHECK(cy->findings.front().detail.contains(QStringLiteral("1.250 mm")));
        CHECK(cy->findings.front().detail.contains(QStringLiteral("0.500 mm")));
    }

    SECTION("courtyard: absent")
    {
        pcb::FootprintDefinition d = goodDef();
        d.entry.courtyardW = 0.0;
        d.entry.courtyardH = 0.0;
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        requireOnlyFault(r, pcb::FootcheckId::Courtyard);
        const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
        REQUIRE(cy->findings.size() == 1);
        CHECK(cy->findings.front().detail.startsWith(QStringLiteral("no courtyard stated")));
    }

    SECTION("pad1: two pads both named '1'")
    {
        pcb::FootprintDefinition d = goodDef();
        d.pads[1].designator = QStringLiteral("1");
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        requireOnlyFault(r, pcb::FootcheckId::Pad1);
        const pcb::FootcheckCheck* p = check(r, pcb::FootcheckId::Pad1);
        REQUIRE(p->findings.size() == 1);
        CHECK(p->findings.front().measured == Approx(2.0).margin(1e-12));
        CHECK(p->findings.front().detail.contains(
            QStringLiteral("pad '1' is stated 2 time(s)")));
    }

    SECTION("pad1: no pad named '1' at all")
    {
        pcb::FootprintDefinition d = goodDef();
        d.pads[0].designator = QStringLiteral("3");
        d.pads[1].designator = QStringLiteral("4");
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        requireOnlyFault(r, pcb::FootcheckId::Pad1);
        CHECK(check(r, pcb::FootcheckId::Pad1)->findings.front().measured == 0.0);
    }

    SECTION("height: the model is 1.500 mm against a declared 1.000 mm")
    {
        pcb::FootcheckModel m;
        m.state = pcb::FootcheckModel::State::Measured;
        m.heightMm = 1.5;
        m.toleranceMm = 0.25;
        m.path = QStringLiteral("3d/FIXTURE.step");
        const pcb::FootcheckReport r = pcb::checkFootprint(goodDef(), options(), m);
        requireOnlyFault(r, pcb::FootcheckId::Height);
        const pcb::FootcheckCheck* h = check(r, pcb::FootcheckId::Height);
        REQUIRE(h->findings.size() == 1);
        CHECK(h->findings.front().measured == Approx(0.5).margin(1e-9));
        CHECK(h->findings.front().threshold == Approx(0.25).margin(1e-9));
        CHECK(h->findings.front().detail.contains(
            QStringLiteral("declared 1.000 mm vs model '3d/FIXTURE.step' 1.500 mm")));
        CHECK(h->findings.front().detail.contains(QStringLiteral("delta +0.500 mm > tolerance "
                                                                 "0.250 mm")));
    }

    SECTION("height: a stated model that does not resolve is NOT JUDGED, with its reason")
    {
        // A path stating ${KICAD9_3DMODEL_DIR} is the ordinary case in a KiCad
        // library: the control cannot measure, so it says so — it does not
        // refuse a footprint whose only sin is the model path syntax.
        pcb::FootcheckModel m;
        m.state = pcb::FootcheckModel::State::Failed;
        m.path = QStringLiteral("${KICAD9_3DMODEL_DIR}/x.step");
        m.error = QStringLiteral("states a variable, and this build resolves no variable path");
        const pcb::FootcheckReport r = pcb::checkFootprint(goodDef(), options(), m);
        INFO(pcb::footcheckToText(r).toStdString());
        CHECK(r.failed() == 0);
        CHECK(r.accepted());
        const pcb::FootcheckCheck* h = check(r, pcb::FootcheckId::Height);
        REQUIRE(h != nullptr);
        CHECK(h->verdict == pcb::FootcheckVerdict::NotJudged);
        CHECK(h->summary.contains(QStringLiteral("does not resolve")));
        CHECK(h->summary.contains(QStringLiteral("${KICAD9_3DMODEL_DIR}/x.step")));
    }

    SECTION("clearance: two through-hole pads (layer 74) ARE a pair")
    {
        // 74 is "every copper layer", not a copper layer: a predicate that asks
        // only `isCopperLayer` puts every through-hole pad off the copper and
        // the check measures NOTHING (measured on an imported KiCad pin header).
        pcb::FootprintDefinition d = goodDef();
        d.pads[0].layer = 74;
        d.pads[1].layer = 74;
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        INFO(pcb::footcheckToText(r).toStdString());
        CHECK(r.failed() == 0);
        const pcb::FootcheckCheck* cl = check(r, pcb::FootcheckId::Clearance);
        REQUIRE(cl != nullptr);
        CHECK(cl->verdict == pcb::FootcheckVerdict::Pass);
        CHECK(cl->measured == 1);
        CHECK(cl->summary.contains(QStringLiteral("smallest 1.500 mm")));
    }

    SECTION("courtyard: an off-centre rectangle stated by the block is used as it is")
    {
        // The KiCad pin header's shape: the anchor sits on pad 1, so the
        // courtyard is NOT centred. Stating its min corner is what makes the
        // containment check honest instead of refusing a good footprint.
        pcb::FootprintDefinition d = goodDef();
        d.entry.courtyardW = 3.0;
        d.entry.courtyardH = 2.0;
        d.entry.courtyardX = -1.3; // x[-1.3,1.7] y[-0.6,1.4]: contains both pads
        d.entry.courtyardY = -0.6;
        d.entry.courtyardOrigin = true;
        const pcb::FootcheckReport r =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        INFO(pcb::footcheckToText(r).toStdString());
        CHECK(r.failed() == 0);
        const pcb::FootcheckCheck* cy = check(r, pcb::FootcheckId::Courtyard);
        REQUIRE(cy != nullptr);
        CHECK(cy->verdict == pcb::FootcheckVerdict::Pass);
        CHECK(cy->summary.contains(QStringLiteral("x[-1.300,1.700] y[-0.600,1.400]")));
        CHECK(cy->summary.contains(QStringLiteral("tightest margin 0.050 mm")));

        // ... and the SAME rectangle one millimetre to the left no longer
        // contains pad '2' (its right edge is 1.000).
        d.entry.courtyardX = -2.3; // x[-2.3,0.7]
        const pcb::FootcheckReport bad =
            pcb::checkFootprint(d, options(), pcb::FootcheckModel{});
        INFO(pcb::footcheckToText(bad).toStdString());
        CHECK(bad.failed() == 1);
        const pcb::FootcheckCheck* cy2 = check(bad, pcb::FootcheckId::Courtyard);
        REQUIRE(cy2 != nullptr);
        CHECK(cy2->findings.front().pads == QStringLiteral("2"));
        CHECK(cy2->findings.front().detail.contains(QStringLiteral("right edge")));
        CHECK(cy2->findings.front().measured == Approx(1.25).margin(1e-9));
        CHECK(cy2->findings.front().threshold == Approx(0.7).margin(1e-9));
    }
}

TEST_CASE("footcheck: all five faults at once — every check names its pad, value and threshold",
          "[footcheck]")
{
    pcb::FootprintDefinition d = goodDef();
    // clearance: pad '2' overlaps pad '1'
    d.pads[1].centre = Vec2d{-0.7, 0.0};
    // pad1: two pads named '1'
    d.pads[1].designator = QStringLiteral("1");
    // hole: a drill wider than its pad
    d.pads[0].holeMm = 0.8;
    // courtyard: narrower than the pads
    d.entry.courtyardW = 1.0;
    // height: the body taller than declared
    pcb::FootcheckModel m;
    m.state = pcb::FootcheckModel::State::Measured;
    m.heightMm = 1.5;
    m.toleranceMm = 0.25;
    m.path = QStringLiteral("3d/FIXTURE.step");

    const pcb::FootcheckReport r = pcb::checkFootprint(d, options(), m);
    const QString text = pcb::footcheckToText(r);
    INFO(text.toStdString());

    CHECK_FALSE(r.accepted());
    CHECK(r.failed() == 5);
    CHECK(r.passed() == 0);
    CHECK(text.contains(QStringLiteral("— REFUSED")));
    for (const pcb::FootcheckCheck& c : r.checks) {
        CHECK(c.verdict == pcb::FootcheckVerdict::Fail);
        CHECK(c.failures >= 1);
        CHECK_FALSE(c.findings.empty());
        for (const pcb::FootcheckFinding& f : c.findings) {
            // The card's demand: a named pad (or pair) and a measured value with
            // its threshold, on EVERY failure line. `pad1` judges a COUNT, so its
            // threshold is the count 1, not a length.
            CHECK_FALSE(f.detail.isEmpty());
            INFO("check " << pcb::footcheckIdToken(c.id).toStdString() << ": "
                          << f.detail.toStdString());
            if (c.id == pcb::FootcheckId::Pad1)
                CHECK(f.detail.contains(QStringLiteral("time(s)")));
            else
                CHECK(f.detail.contains(QStringLiteral("mm")));
        }
    }
    CHECK(check(r, pcb::FootcheckId::Clearance)->findings.front().pads.contains(
        QStringLiteral("/")));
}

TEST_CASE("footcheck: two runs print the same lines in the same order", "[footcheck]")
{
    pcb::FootprintDefinition d = goodDef();
    d.pads[1].centre = Vec2d{-0.7, 0.0};
    d.pads[1].designator = QStringLiteral("1");
    d.pads[0].holeMm = 0.8;
    d.entry.courtyardW = 1.0;

    const QString a = pcb::footcheckToText(pcb::checkFootprint(d, options(), pcb::FootcheckModel{}));
    const QString b = pcb::footcheckToText(pcb::checkFootprint(d, options(), pcb::FootcheckModel{}));
    CHECK(a == b);
    CHECK(a.split(QLatin1Char('\n')) == b.split(QLatin1Char('\n')));

    // And the COMMAND is reproducible too: same library, same lines.
    Rig rig;
    rig.run(QStringLiteral("FOOTCHECK R_0603"));
    const QString first = rig.joinedMessages();
    Rig second;
    second.run(QStringLiteral("FOOTCHECK R_0603"));
    CHECK(first == second.joinedMessages());
}

TEST_CASE("footcheck: a drill carried by the .vkd is read and judged", "[footcheck]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    {
        Document doc;
        BlockDef* block = doc.createBlock(QStringLiteral("DRILLED"), Vec2d{0.0, 0.0});
        // pad '1': 1.6 x 1.6 mm with a 0.8 mm drill, pad '2': 2.54 mm away.
        const auto addPad = [&](const QString& designator, const Vec2d& centre, double side,
                                double hole) {
            const pcb::PadGeometry g = pcb::padGeometry(
                centre, pcb::PadSize{side, side}, 0.0, pcb::PadShape::Rect);
            std::vector<PolyVertex> verts;
            for (const Vec2d& v : g.outline)
                verts.push_back(PolyVertex{v, 0.0});
            auto e = std::make_unique<PolylineEntity>(std::move(verts), true);
            e->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
            e->setExtraValue(QStringLiteral("pcb.layer"), 1);
            e->setExtraValue(QStringLiteral("pcb.pad"), designator);
            if (hole > 0.0)
                e->setExtraValue(QLatin1String(pcb::kPadHoleKey), hole);
            block->entities.push_back(std::move(e));
        };
        addPad(QStringLiteral("1"), Vec2d{-1.27, 0.0}, 1.6, 0.8);
        addPad(QStringLiteral("2"), Vec2d{1.27, 0.0}, 1.6, 0.0);
        QJsonObject bag;
        bag[QStringLiteral("name")] = QStringLiteral("DRILLED");
        bag[QStringLiteral("height_mm")] = 1.0;
        bag[QStringLiteral("courtyard")] =
            QJsonObject{{QStringLiteral("w"), 6.0}, {QStringLiteral("h"), 2.0}};
        block->meta[QString::fromLatin1(pcb::kBlockMetaKey)] = bag;
        QString error;
        REQUIRE(NativeStore::save(doc, dir.filePath(QStringLiteral("DRILLED.vkd")), error));
    }

    LibraryRoot root(dir.path());
    Rig rig;
    rig.run(QStringLiteral("FOOTCHECK DRILLED"));
    const QString text = rig.joinedMessages();
    INFO(text.toStdString());
    // The drill reached the check: 0.8 mm fits inside 1.6 mm, so the check is
    // JUDGED (not "n/a") and passes; the other four pass too and the height is
    // the only one not judged.
    CHECK(text.contains(QStringLiteral("1 through-hole pad(s): every hole fits inside its pad")));
    CHECK(text.contains(QStringLiteral("5 check(s): 4 passed, 0 failed, 1 not judged")));

    // ... and MARGIN makes the same pad fail: 0.8 > 1.6 - 0.9.
    Rig tight;
    tight.run(QStringLiteral("FOOTCHECK DRILLED MARGIN 0.9"));
    const QString tightText = tight.joinedMessages();
    INFO(tightText.toStdString());
    CHECK(tightText.contains(QStringLiteral("hole 0.800 mm > pad 1.600 mm - margin 0.900 mm = "
                                            "0.700 mm")));
    CHECK(tightText.contains(QStringLiteral("— REFUSED")));
}

TEST_CASE("footcheck: a NON-PLATED hole has no annular ring to judge, and says so", "[footcheck]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    struct PadSpec {
        const char* designator;
        double x;
        double side;
        double hole;
        bool plated;
    };
    const auto writeFootprint = [&dir](const QString& name, const std::vector<PadSpec>& pads) {
        Document doc;
        BlockDef* block = doc.createBlock(name, Vec2d{0.0, 0.0});
        for (const PadSpec& s : pads) {
            const pcb::PadGeometry g = pcb::padGeometry(
                Vec2d{s.x, 0.0}, pcb::PadSize{s.side, s.side}, 0.0, pcb::PadShape::Rect);
            std::vector<PolyVertex> verts;
            for (const Vec2d& v : g.outline)
                verts.push_back(PolyVertex{v, 0.0});
            auto e = std::make_unique<PolylineEntity>(std::move(verts), true);
            e->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
            e->setExtraValue(QStringLiteral("pcb.layer"), 1);
            e->setExtraValue(QStringLiteral("pcb.pad"), QString::fromLatin1(s.designator));
            if (s.hole > 0.0)
                e->setExtraValue(QLatin1String(pcb::kPadHoleKey), s.hole);
            // The tag both import bridges write (LIB-9): "1"/"0".
            e->setExtraValue(QLatin1String(pcb::kPadPlatedKey),
                             s.plated ? QStringLiteral("1") : QStringLiteral("0"));
            block->entities.push_back(std::move(e));
        }
        QJsonObject bag;
        bag[QStringLiteral("name")] = name;
        bag[QStringLiteral("height_mm")] = 1.0;
        bag[QStringLiteral("courtyard")] =
            QJsonObject{{QStringLiteral("x"), -3.0},
                        {QStringLiteral("y"), -1.0},
                        {QStringLiteral("w"), 6.0},
                        {QStringLiteral("h"), 2.0}};
        block->meta[QString::fromLatin1(pcb::kBlockMetaKey)] = bag;
        QString error;
        REQUIRE(NativeStore::save(doc, dir.filePath(name + QStringLiteral(".vkd")), error));
    };

    // A MIXED footprint: one plated through-hole and one BARE mounting hole whose
    // drill is WIDER than its copper (0.8 mm pad, 1.6 mm hole — the measured
    // 524265-E shape). The plated one is judged; the bare one is named, not
    // refused: a bare hole has no ring, so there is nothing for the rule to hold.
    writeFootprint(QStringLiteral("MIXED"),
                   {{"1", -1.27, 1.6, 0.8, true}, {"MH1", 1.27, 0.8, 1.6, false}});
    {
        LibraryRoot root(dir.path());
        Rig rig;
        const auto res = rig.run(QStringLiteral("FOOTCHECK MIXED"));
        CHECK(res.ok);
        const QString text = rig.joinedMessages();
        INFO(text.toStdString());
        CHECK(text.contains(QStringLiteral("hole      pass 1 through-hole pad(s): every hole fits "
                                           "inside its pad")));
        CHECK(text.contains(QStringLiteral("1 non-plated hole(s) 'MH1': no annular ring is "
                                           "expected")));
        CHECK_FALSE(text.contains(QStringLiteral("— REFUSED")));
        CHECK(text.contains(QStringLiteral("4 passed, 0 failed, 1 not judged")));
    }

    // ALL BARE: nothing to judge, so the check says `n/a` — never `pass`, which
    // would claim it had verified a ring that does not exist. Pad '1' (no hole)
    // keeps the pad1 check out of the picture.
    writeFootprint(QStringLiteral("BARE"),
                   {{"1", -2.54, 0.8, 0.0, true}, {"MH1", 0.0, 0.8, 1.6, false},
                    {"MH2", 2.54, 0.8, 1.3, false}});
    {
        LibraryRoot root(dir.path());
        Rig rig;
        rig.run(QStringLiteral("FOOTCHECK BARE"));
        const QString text = rig.joinedMessages();
        INFO(text.toStdString());
        CHECK(text.contains(QStringLiteral("hole      n/a  2 non-plated hole(s) 'MH1', 'MH2': no "
                                           "annular ring is expected")));
        CHECK(text.contains(QStringLiteral("3 passed, 0 failed, 2 not judged")));
        CHECK_FALSE(text.contains(QStringLiteral("— REFUSED")));
    }

    // THE PLATED CASE IS NOT WEAKENED. The same 0.8 mm pad with a 1.6 mm drill,
    // stated PLATED, is still refused exactly as before — the rule did not get
    // softer, it got an exception that only a bare hole can claim.
    writeFootprint(QStringLiteral("PLATED"),
                   {{"1", 0.0, 0.8, 1.6, true}, {"2", 2.54, 0.8, 0.6, true}});
    {
        LibraryRoot root(dir.path());
        Rig rig;
        rig.run(QStringLiteral("FOOTCHECK PLATED"));
        const QString text = rig.joinedMessages();
        INFO(text.toStdString());
        CHECK(text.contains(QStringLiteral("1 of 2 through-hole pad(s) wider than their copper")));
        CHECK(text.contains(QStringLiteral("hole 1.600 mm > pad 0.800 mm - margin 0.000 mm = 0.800 "
                                           "mm")));
        CHECK(text.contains(QStringLiteral("— REFUSED")));
    }
}

TEST_CASE("footcheck: the command answers for the library, refuses an unknown name, and an "
          "explicit CLEARANCE decides",
          "[footcheck]")
{
    SECTION("the whole library")
    {
        Rig rig;
        rig.run(QStringLiteral("FOOTCHECK"));
        const QString text = rig.joinedMessages();
        INFO(text.toStdString());
        CHECK(text.contains(QStringLiteral("FOOTCHECK R_0603")));
        CHECK(text.contains(QStringLiteral("FOOTCHECK SOT23")));
        CHECK(text.contains(QStringLiteral("accepted")));
        // LIB-15: the two shipped entries stay accepted with ZERO failures.
        // The three imported real packages are REFUSED for NAMED reasons
        // (undeclared height; SM02B courtyard): a failure reported by
        // FOOTCHECK is information about the vendor data, never something this
        // test repairs or hides. The count and the reasons are asserted.
        CHECK(text.contains(QStringLiteral("FOOTCHECK B2BXHAMLFSN")));
        CHECK(text.contains(QStringLiteral("FOOTCHECK 524265E")));
        CHECK(text.contains(QStringLiteral("FOOTCHECK SM02B-SRSS-TB_LF__SN_")));
        CHECK(text.contains(QStringLiteral("5 footprint(s)")));
        CHECK(text.contains(QStringLiteral("2 accepted, 3 REFUSED")));
        CHECK(text.contains(QStringLiteral("height    FAIL")));
        CHECK(text.contains(QStringLiteral("courtyard FAIL")));
    }

    SECTION("an unknown name is refused by name")
    {
        Rig rig;
        const auto res = rig.run(QStringLiteral("FOOTCHECK NOPE"));
        INFO(rig.joinedMessages().toStdString());
        CHECK(res.ok);
        CHECK(rig.joinedMessages().contains(
            QStringLiteral("FOOTCHECK: no footprint 'NOPE'")));
    }

    SECTION("CLEARANCE above the shipped gap refuses R_0603")
    {
        Rig rig;
        rig.run(QStringLiteral("FOOTCHECK R_0603 CLEARANCE 0.9"));
        const QString text = rig.joinedMessages();
        INFO(text.toStdString());
        CHECK(text.contains(QStringLiteral("CLEARANCE 0.9000 mm from the command line")));
        CHECK(text.contains(QStringLiteral("0.850 mm < 0.9000 mm")));
        CHECK(text.contains(QStringLiteral("— REFUSED")));
    }

    SECTION("the default threshold is quoted as a default")
    {
        Rig rig;
        rig.run(QStringLiteral("FOOTCHECK R_0603"));
        CHECK(rig.joinedMessages().contains(
            QStringLiteral("no Clearance rule in this session: the Altium default 10 mil")));
    }
}
