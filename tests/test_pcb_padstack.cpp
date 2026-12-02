#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QByteArray>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QStringList>
#include <QTemporaryDir>
#include <QVector>

#include <cmath>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "io/PcbDocPadStack.h"
#include "io/PcbDocWriter.h"
#include "io/QueryJson.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/Drc.h"
#include "pcb/LayerTable.h"
#include "pcb/NetClass.h"
#include "pcb/PadStack.h"
#include "pcb/Polygon.h"
#include "pcb/RuleSets.h"

// M9 (PCB-B5) — DIMENSIONS DE PAD PAR COUCHE.
//
// The practitioner's reformulation (verdict of 2026-11-29, t_9fec9cf5) is the
// spec: not the exotic shape, but THE SAME SHAPES WITH DIFFERENT DIMENSIONS PER
// LAYER. Every claim below is built so that it can FAIL:
//
//   * THE GEOMETRY IS ONE FUNCTION — a pad drawn at (shape, size, rotation) is
//     read back by padFrame() to the same shape, size, centre and rotation, for
//     all four shapes the document can hold, at several rotations. If the two
//     ever disagree, "the pad on this layer" would mean two outlines;
//   * THE ALTIUM TABLE IS DECODED, NOT GUESSED — the 651-byte sub-record 6 of
//     S5M0PCBA1 (measured byte by byte on 2026-11-30, layout in
//     io/PcbDocPadStack.h) is rebuilt here and read: a SIMPLE pad keeps nothing,
//     a top/middle/bottom pad keeps ONE "INNER" entry, a full-stack pad keeps a
//     per-layer entry, and an unknown length is REFUSED by name;
//   * THE DRC MEASURES THE LAYER — a toy board whose only violation exists on
//     MID1 provokes it (pad enlarged on that layer only), then loses it when the
//     number is corrected, then loses the whole table on RESET;
//   * A MONO-DIMENSIONAL PAD DOES NOT MOVE — on S5M0PCBA1 no pad has a differing
//     dimension (measured: 0 of 202), so the document digest and every PCBDRC
//     counter are exactly what they were before this card;
//   * THE COMMAND IS ONE TRANSACTION ON ONE ENTITY — one UNDO takes the whole
//     command back, and every refusal is named;
//   * THE .vkd KEEPS IT — save, reopen, same table.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

bool haveBoard(const char* board) { return QFileInfo::exists(pcbRef(board)); }

struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("test")); }
    ~OpenTx() { doc.commitTransaction(); }
};

// A pad as the reader draws it: a circle when round, a closed polyline
// otherwise, both through the ONE geometry function (pcb/PadStack.h).
EntityId addPad(Document& doc, const QString& comp, const QString& pad, const QString& net,
                int altiumLayer, const Vec2d& centre, pcb::PadShape shape, double w, double h,
                double rotationRad = 0.0)
{
    const pcb::PadGeometry g = pcb::padGeometry(centre, pcb::PadSize{w, h}, rotationRad, shape);
    EntityId id = kInvalidEntityId;
    if (g.circle) {
        auto c = std::make_unique<CircleEntity>(g.centre, g.radius);
        c->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
        id = doc.addEntity(std::move(c));
    } else {
        std::vector<PolyVertex> verts;
        for (const Vec2d& p : g.outline)
            verts.push_back(PolyVertex{p, 0.0});
        auto p = std::make_unique<PolylineEntity>(std::move(verts), true);
        p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
        id = doc.addEntity(std::move(p));
    }
    Entity* e = doc.entity(id);
    REQUIRE(e != nullptr);
    e->setExtraValue(QStringLiteral("pcb.comp"), comp);
    e->setExtraValue(QStringLiteral("pcb.pad"), pad);
    e->setExtraValue(QStringLiteral("pcb.layer"), altiumLayer);
    if (!net.isEmpty())
        e->setExtraValue(QStringLiteral("pcb.net"), net);
    // The layers a board carries are document layers, created by the importer;
    // the command refuses a layer the DOCUMENT does not have, so the fixture has
    // to create them the same way.
    for (int layer = 1; layer <= 32; ++layer)
        if (layer == altiumLayer || layer == 74)
            doc.ensureLayer(pcb::pcbLayerInfo(layer).name, 0xFFFFFF);
    return id;
}

EntityId addTrack(Document& doc, const QString& net, int altiumLayer, const Vec2d& a,
                  const Vec2d& b, double width)
{
    std::vector<PolyVertex> verts{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}};
    auto t = std::make_unique<PolylineEntity>(std::move(verts), false);
    t->setWidth(width);
    t->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    t->setExtraValue(QStringLiteral("pcb.net"), net);
    t->setExtraValue(QStringLiteral("pcb.layer"), altiumLayer);
    doc.ensureLayer(pcb::pcbLayerInfo(altiumLayer).name, 0xFFFFFF);
    return doc.addEntity(std::move(t));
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
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"),
                                          QString::number(gapMm, 'f', 4) + QStringLiteral("mm")));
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

// The toy board of the acceptance criterion: a through-hole pad (+5V) sitting
// on every copper layer, a GND track on MID1 that clears it by 0.4 mm, and a
// 0.2 mm clearance rule. A pad whose MID1 copper grows past 1.4 mm reaches the
// track: the violation can therefore only come from the PER-LAYER number.
struct Toy {
    Document doc;
    pcb::RuleLibrary rules = libraryWithClearance(0.2);
    EntityId pad = kInvalidEntityId;

    Toy()
    {
        for (const int layer : {1, 2, 32})
            doc.ensureLayer(pcb::pcbLayerInfo(layer).name, 0xFFFFFF);
        OpenTx tx(doc);
        pad = addPad(doc, QStringLiteral("U1"), QStringLiteral("1"), QStringLiteral("+5V"), 74,
                     Vec2d{0.0, 0.0}, pcb::PadShape::Circle, 1.0, 1.0);
        addTrack(doc, QStringLiteral("GND"), 2, Vec2d{1.0, 2.0}, Vec2d{1.0, -2.0}, 0.2);
    }

    pcb::DrcReport drc() const
    {
        pcb::NetClassSet classes;
        return pcb::runDrc(doc, classes, rules, pcb::ClearanceMatrix());
    }
};

QString logOf(const CommandContext& ctx)
{
    QString log;
    for (const QString& m : ctx.messages())
        log += m + QLatin1Char('\n');
    return log;
}

// The 171-byte sub-record 5 of pad "2" of S5M0PCBA1, rebuilt field by field:
// layer 1, top size 236220 x 354331 units, hole 0, shape 1, mode at byte 62.
QByteArray sub5(int padMode, qint32 topX, qint32 topY, qint32 midX, qint32 midY, qint32 botX,
                qint32 botY)
{
    QByteArray b(171, '\0');
    const auto put32 = [&b](int o, qint32 v) {
        b[o] = char(v & 0xFF);
        b[o + 1] = char((v >> 8) & 0xFF);
        b[o + 2] = char((v >> 16) & 0xFF);
        b[o + 3] = char((v >> 24) & 0xFF);
    };
    b[0] = 1; // layer code: TOP
    put32(21, topX);
    put32(25, topY);
    put32(29, midX);
    put32(33, midY);
    put32(37, botX);
    put32(41, botY);
    b[49] = 1; // top shape: circle/oval
    b[50] = 1; // mid shape
    b[51] = 1; // bottom shape
    b[62] = char(padMode);
    return b;
}

// The 651-byte sub-record 6 of the same pad, as measured: 29 X + 29 Y + 29
// shapes, then the hole/slot/offset block, then the alt-shape and corner-radius
// tables. `inner` is what each of the 29 inner layers states.
QByteArray sub6(const QVector<qint32>& innerX, const QVector<qint32>& innerY)
{
    QByteArray b(651, '\0');
    const auto put32 = [&b](int o, qint32 v) {
        b[o] = char(v & 0xFF);
        b[o + 1] = char((v >> 8) & 0xFF);
        b[o + 2] = char((v >> 16) & 0xFF);
        b[o + 3] = char((v >> 24) & 0xFF);
    };
    for (int i = 0; i < 29 && i < innerX.size(); ++i)
        put32(i * 4, innerX.at(i));
    for (int i = 0; i < 29 && i < innerY.size(); ++i)
        put32(116 + i * 4, innerY.at(i));
    for (int i = 0; i < 29; ++i)
        b[232 + i] = 1; // inner shapes: circle, like the top one
    for (int i = 0; i < 32; ++i) {
        b[532 + i] = 9;  // alt shapes (rounded rectangle codes, not modelled)
        b[564 + i] = 18; // corner radii
    }
    return b;
}

QVector<qint32> repeated(qint32 v, int n)
{
    QVector<qint32> out;
    for (int i = 0; i < n; ++i)
        out.push_back(v);
    return out;
}

} // namespace

// ---------------------------------------------------------------- geometry

TEST_CASE("pad stack: padFrame is the inverse of padGeometry for every shape", "[padstack][geom]")
{
    Document doc;
    const double kUnit = 2.54e-6;
    struct Case {
        pcb::PadShape shape;
        double w, h, rot;
    };
    const std::vector<Case> cases{
        {pcb::PadShape::Circle, 1.6, 1.6, 0.0},
        {pcb::PadShape::Rect, 1.8, 0.45, 0.0},
        {pcb::PadShape::Rect, 0.9, 0.6, M_PI / 4.0},
        {pcb::PadShape::Octagon, 1.2, 1.0, 0.3},
        {pcb::PadShape::Oval, 2.0, 0.8, 0.0},
        {pcb::PadShape::Oval, 0.8, 2.0, -M_PI / 3.0},
        {pcb::PadShape::Oval, 1.4, 0.9, M_PI / 2.0},
    };
    for (const Case& c : cases) {
        OpenTx tx(doc);
        const Vec2d centre{3.25, -7.5};
        const EntityId id = addPad(doc, QStringLiteral("U1"), QStringLiteral("1"), QString(),
                                   1, centre, c.shape, c.w, c.h, c.rot);
        const Entity* e = doc.entity(id);
        REQUIRE(e != nullptr);
        pcb::PadFrame f;
        REQUIRE(pcb::padFrame(*e, f));
        CHECK(f.centre.x == Catch::Approx(centre.x).margin(kUnit));
        CHECK(f.centre.y == Catch::Approx(centre.y).margin(kUnit));
        // A circle states no rotation: the shape is round, so any angle is the
        // same pad. Everything else must come back as it was built.
        if (c.shape == pcb::PadShape::Circle) {
            CHECK(f.shape == pcb::PadShape::Circle);
            CHECK(f.size.w == Catch::Approx(c.w).margin(1e-9));
            CHECK(f.size.h == Catch::Approx(c.h).margin(1e-9));
        } else {
            CHECK(int(f.shape) == int(c.shape));
            // The rotation is modulo pi for a shape with two axes of symmetry
            // (rect, octagon, oval): a pad turned by 180 degrees is the same pad.
            // An oval's frame runs along its LONG axis, so an oval built with the
            // long side on Y comes back turned by a quarter turn.
            const double expected =
                c.shape == pcb::PadShape::Oval && c.w < c.h ? c.rot + M_PI / 2.0 : c.rot;
            double d = std::fmod(std::abs(f.rotation - expected), M_PI);
            d = std::min(d, M_PI - d);
            CHECK(d == Catch::Approx(0.0).margin(1e-9));
            // An oval's frame runs along its LONG axis, so its pair comes back
            // ordered w >= h whatever order it was built with.
            if (c.shape == pcb::PadShape::Oval) {
                CHECK(f.size.w == Catch::Approx(std::max(c.w, c.h)).margin(1e-6));
                CHECK(f.size.h == Catch::Approx(std::min(c.w, c.h)).margin(1e-6));
            } else {
                CHECK(f.size.w == Catch::Approx(c.w).margin(1e-6));
                CHECK(f.size.h == Catch::Approx(c.h).margin(1e-6));
            }
        }
    }
}

TEST_CASE("pad stack: the table is JSON on one entity key, absent when empty", "[padstack][model]")
{
    Document doc;
    OpenTx tx(doc);
    const EntityId id = addPad(doc, QStringLiteral("U1"), QStringLiteral("1"), QStringLiteral("A"),
                               74, Vec2d{0, 0}, pcb::PadShape::Circle, 1.0, 1.0);
    Entity* e = doc.entity(id);
    REQUIRE(e != nullptr);
    CHECK(pcb::padStackOf(*e).empty());
    CHECK(!e->extra().contains(QStringLiteral("pcb.padstack")));

    pcb::PadStack s;
    pcb::PadLayerEntry inner;
    inner.hasSize = true;
    inner.size = pcb::PadSize{0.8, 0.8};
    s.setEntry(pcb::PadStack::kInnerLayer, inner);
    pcb::PadLayerEntry bottom;
    bottom.hasAntipad = true;
    bottom.antipad = 0.3;
    s.setEntry(32, bottom);
    pcb::setPadStack(*e, s);

    const pcb::PadStack back = pcb::padStackOf(*e);
    REQUIRE(back.layers().size() == 2);
    CHECK(back.hasEntry(pcb::PadStack::kInnerLayer));
    CHECK(back.hasEntry(32));
    CHECK(back.sizeOn(2, {1.0, 1.0}).w == Catch::Approx(0.8));
    CHECK(back.sizeOn(31, {1.0, 1.0}).w == Catch::Approx(0.8)); // INNER covers 2..31
    CHECK(back.sizeOn(32, {1.0, 1.0}).w == Catch::Approx(1.0));  // BOTTOM states no size
    CHECK(back.sizeOn(1, {1.0, 1.0}).w == Catch::Approx(1.0));   // TOP is the drawing
    CHECK(back.entryFor(32)->hasAntipad);

    // An empty entry is a removal: no dead rows, and an empty table is the key
    // GONE, not an empty object.
    pcb::PadLayerEntry none;
    pcb::PadStack copy = back;
    copy.setEntry(32, none);
    CHECK(copy.layers().size() == 1);
    pcb::setPadStack(*e, copy);
    CHECK(e->extra().contains(QStringLiteral("pcb.padstack")));
    CHECK(pcb::padStackOf(*e).layers().size() == 1);
    copy.clear();
    pcb::setPadStack(*e, copy);
    CHECK(!e->extra().contains(QStringLiteral("pcb.padstack")));
}

// ------------------------------------------------------- the Altium record

TEST_CASE("pad stack: the Pads6 table is decoded for what it states", "[padstack][altium]")
{
    const double kUnit = 0.0254 * 1e-4; // 1/10 000 mil, in mm
    const qint32 top = 236220;          // 0.6 mm, pad 2 of S5M0PCBA1
    const qint32 topY = 354331;         // 0.9 mm
    const auto plain = sub6(repeated(top, 29), repeated(topY, 29));

    SECTION("a SIMPLE pad keeps nothing, even with a full table")
    {
        const io::PadStackRead r =
            io::readPadStackTable(sub5(0, top, topY, top, topY, top, topY), plain, kUnit);
        CHECK(r.error.isEmpty());
        CHECK(r.padMode == 0);
        CHECK(r.hasInnerTable);
        CHECK(r.entries == 0); // a simple pad states no per-layer entry at all
        CHECK(r.applied == 0);
        CHECK(!r.shapeDiffers);
        CHECK(r.stack.empty());
    }

    SECTION("a TOP/MIDDLE/BOTTOM pad keeps ONE inner entry, not thirty")
    {
        // The mid size differs from the top one: 1.2 mm instead of 0.6 mm.
        const qint32 mid = qint32(1.2 / kUnit);
        const io::PadStackRead r =
            io::readPadStackTable(sub5(1, top, topY, mid, mid, top, topY), plain, kUnit);
        CHECK(r.error.isEmpty());
        CHECK(r.padMode == 1);
        CHECK(r.entries == 2); // mid + bottom, both stated
        CHECK(r.applied == 1); // only the mid one differs from the drawing
        REQUIRE(r.stack.layers().size() == 1);
        CHECK(r.stack.hasEntry(pcb::PadStack::kInnerLayer));
        CHECK(r.stack.entryFor(5)->hasSize);
        CHECK(r.stack.entryFor(5)->size.w == Catch::Approx(1.2).margin(1e-6));
        CHECK(r.stack.entryFor(1) == nullptr); // the top layer is the drawing
    }

    SECTION("a FULL-STACK pad keeps the inner entries that differ")
    {
        QVector<qint32> xs = repeated(top, 29);
        QVector<qint32> ys = repeated(topY, 29);
        xs[0] = qint32(1.5 / kUnit); // Altium layer 3 (MID2)
        ys[0] = qint32(1.5 / kUnit);
        const io::PadStackRead r =
            io::readPadStackTable(sub5(2, top, topY, top, topY, top, topY), sub6(xs, ys), kUnit);
        CHECK(r.error.isEmpty());
        CHECK(r.padMode == 2);
        CHECK(r.entries == 31); // mid + bottom + 29 inner layers
        CHECK(r.applied == 1);  // the one that differs
        REQUIRE(r.stack.layers().size() == 1);
        CHECK(r.stack.hasEntry(3));
        CHECK(r.stack.entry(3)->size.w == Catch::Approx(1.5).margin(1e-6));
    }

    SECTION("a per-layer SHAPE difference is counted, not applied")
    {
        QByteArray s6 = plain;
        s6[232] = 2; // inner layer 3 states a rectangle where the top is a circle
        const io::PadStackRead r =
            io::readPadStackTable(sub5(2, top, topY, top, topY, top, topY), s6, kUnit);
        CHECK(r.shapeDiffers);
        CHECK(r.applied == 0); // dimensions equal: nothing to write
        CHECK(r.stack.empty());
    }

    SECTION("an unknown sub-record 6 length is a NAMED refusal")
    {
        const io::PadStackRead r =
            io::readPadStackTable(sub5(0, top, topY, top, topY, top, topY), QByteArray(100, '\0'),
                                  kUnit);
        CHECK(r.unreadable);
        CHECK(r.error.contains(QStringLiteral("596")));
        CHECK(r.stack.empty());
    }
}

// ------------------------------------------------------------------ the DRC

TEST_CASE("pad stack: the clearance uses the copper of the layer considered", "[padstack][drc]")
{
    Toy t;
    // Before any table: the pad (0.5 mm radius) clears the GND track by 0.4 mm.
    pcb::DrcReport rep = t.drc();
    CHECK(rep.clearanceViolations == 0);
    CHECK(rep.padsWithStack == 0);
    CHECK(rep.clearancePerLayer == 0);
    CHECK(rep.minClearance == Catch::Approx(0.4).margin(1e-6));

    SelectionSet selection;
    CommandContext ctx(t.doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    // Enlarge the pad on MID1 only: 2.0 mm of copper reaches the track.
    CommandProcessor::Result r =
        proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=2.0x2.0"), true);
    REQUIRE(r.ok);
    CHECK(logOf(ctx).contains(QStringLiteral("MID1 copper 2.0000 x 2.0000 mm")));

    rep = t.drc();
    CHECK(rep.padsWithStack == 1);
    CHECK(rep.clearancePerLayer > 0);
    REQUIRE(rep.clearanceViolations == 1);
    CHECK(rep.violations.at(0).layer == 2);
    CHECK(rep.violations.at(0).pair == QLatin1String("pad/track"));
    CHECK(rep.violations.at(0).detail.contains(QStringLiteral("per-layer copper")));
    // The violation is on MID1 and nowhere else: on TOP and BOTTOM the pad is
    // still the drawn 1.0 mm and the track is not there at all.
    for (const pcb::DrcViolation& v : rep.violations)
        CHECK(v.layer == 2);

    // CORRECTED: 1.2 mm of copper on MID1 clears the track again (0.3 mm).
    ctx.clearMessages();
    r = proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=1.2x1.2"), true);
    REQUIRE(r.ok);
    rep = t.drc();
    CHECK(rep.clearanceViolations == 0);
    CHECK(rep.clearancePerLayer > 0); // still measured per layer, just no longer in the way
    CHECK(rep.minClearance == Catch::Approx(0.3).margin(1e-6));

    // RESET brings the pad back to ONE dimension: the table is gone.
    ctx.clearMessages();
    r = proc.submit(QStringLiteral("PCBPADSTACK U1.1 RESET"), true);
    REQUIRE(r.ok);
    CHECK(logOf(ctx).contains(QStringLiteral("mono-dimensional")));
    const Entity* pad = t.doc.entity(t.pad);
    REQUIRE(pad != nullptr);
    CHECK(!pad->extra().contains(QStringLiteral("pcb.padstack")));
    rep = t.drc();
    CHECK(rep.padsWithStack == 0);
    CHECK(rep.minClearance == Catch::Approx(0.4).margin(1e-6));
}

TEST_CASE("pad stack: the command is one transaction and every refusal is named",
          "[padstack][cmd]")
{
    Toy t;
    SelectionSet selection;
    CommandContext ctx(t.doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    const Entity* pad = t.doc.entity(t.pad);
    REQUIRE(pad != nullptr);
    const QString digest0 = queryjson::documentDigest(t.doc);

    // The report of a pad without a table says so.
    CommandProcessor::Result r = proc.submit(QStringLiteral("PCBPADSTACK U1.1"), true);
    REQUIRE(r.ok);
    CHECK(logOf(ctx).contains(QStringLiteral("mono-dimensional")));
    CHECK(logOf(ctx).contains(QStringLiteral("on MULTI")));

    // A refused dimension leaves the document untouched (no undo step).
    const int depth0 = t.doc.undoDepth();
    ctx.clearMessages();
    r = proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=0x1"), true);
    CHECK(logOf(ctx).contains(QStringLiteral("is not a dimension")));
    CHECK(queryjson::documentDigest(t.doc) == digest0);
    CHECK(t.doc.undoDepth() == depth0);

    // Named refusals: unknown pad, non-copper layer, layer the board lacks, the
    // layer the pad is drawn on, a plane connection where there is no copper.
    // A refusal that explains itself is a verdict, not a failure: the processor
    // hands back ok=true and the reason is in the log (guardSilentCancellation,
    // CommandProcessor.cpp). What matters is that the document did not move.
    ctx.clearMessages();
    proc.submit(QStringLiteral("PCBPADSTACK Z9.1 SIZE MID1=1x1"), true);
    CHECK(logOf(ctx).contains(QStringLiteral("no pad Z9.1")));
    CHECK(queryjson::documentDigest(t.doc) == digest0);

    ctx.clearMessages();
    proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE OVERLAY_TOP=1x1"), true);
    CHECK(logOf(ctx).contains(QStringLiteral("not a copper layer")));
    CHECK(queryjson::documentDigest(t.doc) == digest0);

    ctx.clearMessages();
    proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID4=1x1"), true);
    CHECK(logOf(ctx).contains(QStringLiteral("carries no copper layer MID4")));
    CHECK(queryjson::documentDigest(t.doc) == digest0);

    ctx.clearMessages();
    proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE INNER=0.9x0.9"), true);
    // INNER is the "every inner layer" key: legal on a board that HAS inner
    // layers (this fixture has MID1), and it is what a top/middle/bottom pad
    // keeps instead of thirty identical entries.
    CHECK(logOf(ctx).contains(QStringLiteral("INNER copper 0.9000 x 0.9000 mm")));
    {
        const pcb::PadStack s = pcb::padStackOf(*t.doc.entity(t.pad));
        REQUIRE(s.layers().size() == 1);
        CHECK(s.hasEntry(pcb::PadStack::kInnerLayer));
        CHECK(s.sizeOn(2, {1.0, 1.0}).w == Catch::Approx(0.9)); // MID1 gets it
        CHECK(s.sizeOn(1, {1.0, 1.0}).w == Catch::Approx(1.0)); // TOP is the drawing
    }
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK U1.1 RESET"), true).ok);
    CHECK(queryjson::documentDigest(t.doc) == digest0);

    // ANTIPAD and THERMAL on the same layer is a contradiction, not a choice.
    proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=1.2x1.2"), true);
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK U1.1 ANTIPAD MID1=0.3"), true).ok);
    const QString withAntipadOnly = queryjson::documentDigest(t.doc);
    ctx.clearMessages();
    proc.submit(QStringLiteral("PCBPADSTACK U1.1 THERMAL MID1=0.5x0.3"), true);
    CHECK(logOf(ctx).contains(QStringLiteral("either cleared or connected")));
    CHECK(queryjson::documentDigest(t.doc) == withAntipadOnly);

    // ANTIPAD on a layer the pad has no copper on is refused by name.
    t.doc.beginTransaction(QStringLiteral("fixture"));
    const EntityId smd = addPad(t.doc, QStringLiteral("R1"), QStringLiteral("2"),
                                QStringLiteral("A"), 1, Vec2d{5, 5}, pcb::PadShape::Rect, 0.8,
                                0.8);
    t.doc.commitTransaction();
    REQUIRE(smd != kInvalidEntityId);
    ctx.clearMessages();
    proc.submit(QStringLiteral("PCBPADSTACK R1.2 ANTIPAD MID1=0.3"), true);
    CHECK(logOf(ctx).contains(QStringLiteral("has no copper on MID1")));

    // The pad the user names as drawn on TOP cannot take a TOP size entry.
    ctx.clearMessages();
    proc.submit(QStringLiteral("PCBPADSTACK R1.2 SIZE TOP=1x1"), true);
    CHECK(logOf(ctx).contains(QStringLiteral("is the layer this pad is DRAWN on")));

    // ONE UNDO takes the whole command back — the antipad written above, and
    // nothing else.
    const QString withAntipad = queryjson::documentDigest(t.doc);
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=1.6x1.6"), true).ok);
    CHECK(queryjson::documentDigest(t.doc) != withAntipad);
    t.doc.undo();
    CHECK(queryjson::documentDigest(t.doc) == withAntipad);

    // A command that changes nothing commits nothing.
    const int depth = t.doc.undoDepth();
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=1.6x1.6"), true).ok);
    const int depthAfter = t.doc.undoDepth();
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=1.6x1.6"), true).ok);
    CHECK(logOf(ctx).contains(QStringLiteral("nothing changed")));
    CHECK(t.doc.undoDepth() == depthAfter);
    CHECK(depthAfter == depth + 1);
    (void)smd;
}

TEST_CASE("pad stack: the .vkd keeps the table across save and reload", "[padstack][store]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("toy.vkd"));

    Toy t;
    SelectionSet selection;
    CommandContext ctx(t.doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK U1.1 SIZE MID1=1.2x1.2"), true).ok);
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK U1.1 ANTIPAD BOTTOM=0.3"), true).ok);

    const QString digest = queryjson::documentDigest(t.doc);
    QString error;
    REQUIRE(NativeStore::save(t.doc, path, error));

    Document back;
    std::unique_ptr<Document> loaded = NativeStore::load(path, error);
    REQUIRE(loaded);
    CHECK(queryjson::documentDigest(*loaded) == digest);

    const Entity* pad = nullptr;
    for (const EntityId id : loaded->drawOrder())
        if (loaded->entity(id)->extra().value(QStringLiteral("pcb.pad")).toString()
            == QLatin1String("1"))
            pad = loaded->entity(id);
    REQUIRE(pad != nullptr);
    const pcb::PadStack s = pcb::padStackOf(*pad);
    REQUIRE(s.layers().size() == 2);
    CHECK(s.sizeOn(2, {1.0, 1.0}).w == Catch::Approx(1.2));
    CHECK(s.entryFor(32)->hasAntipad);
    CHECK(s.entryFor(32)->antipad == Catch::Approx(0.3));
}

// ------------------------------------------------------ the reference boards
TEST_CASE("pad stack: S5M0PCBA1 does not move — same digest, same DRC", "[padstack][ref]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("the S5M0 board kit is not on this machine (/home/lex/computer/pcbdoc-ref)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    REQUIRE(imp.document);

    // What the file states about the per-layer table, measured on 2026-11-30:
    // 52 pads carry the 651-byte table, 2 pads state a different SHAPE per layer,
    // and NO pad states a different DIMENSION — which is why nothing below moves.
    CHECK(imp.stats.pads == 202);
    CHECK(imp.stats.padInnerTables == 52);
    CHECK(imp.stats.padShapeDiffs == 2);
    CHECK(imp.stats.padStacks == 0);
    CHECK(imp.stats.padStacksUnreadable == 0);

    // The digest the board had before this card: the geometry refactor
    // (padGeometry) is bit-for-bit the reader it replaced.
    //
    // PCB-A4 moved this pin ONCE, and by TAGS ONLY: `pcb.zone` /
    // `pcb.zone.imported` on the 288 entities of the two poured zones plus the
    // `pcb.zone.contour` of their first `region`. No geometry changed — the
    // entity count above and every DRC counter below are the ones this card did
    // not touch, and the two exports of this board (before and after a REBUILD)
    // are the same 107/107 streams, byte for byte. Measured on 2026-11-30:
    // 6d380550… → 2b0e26e6…, entityCount 1519 → 1519. (This digest hashes the
    // entity JSON, tags included — see pcb/Polygon.h `netGeometryDigest`, whose
    // comment said "tags left out" and was wrong until A4 read the code.)
    CHECK(imp.document->entityCount() == 1519);
    // PCB-IMPORT-PASTE moved this pin ONCE, and by TAGS ONLY again: every pad now
    // carries the two openings it owns (`pcb.mask.paste` / `pcb.mask.solder`), so
    // the entity JSON the digest hashes grew two keys per pad. No geometry moved,
    // no entity was added or removed — the entity count above and every DRC
    // counter below are exactly what they were. Measured on 2026-11-30:
    // 2b0e26e6… → 882dc44f…, entityCount 1519 → 1519.
    //
    // LIB-12 moved it ONCE MORE, still by TAGS ONLY: the drill is now ported, so
    // 69 pads and 113 vias carry `pcb.drill` (mm) and that is one more key on 182
    // entities. No geometry moved, no entity was added or removed — the counts
    // below are untouched and the writer writes the same hole bytes back (the
    // round-trip case in test_pcbdoc_write.cpp says so). Measured on 2026-12-02:
    // 882dc44f… → 9e7a4b0c….
    CHECK(queryjson::documentDigest(*imp.document)
          == QLatin1String("9e7a4b0c75f8c88e4208aac577f05aefb47c6cc40c0934ad4a0f7fb30a0fda37"));
    // LIB-12: the drill, counted from the file: 69 of the 202 pads state a hole
    // (the other 133 are the surface-mount ones) and all 113 vias do. The
    // per-tool histogram is the kit's own NC-drill report, tool for tool —
    // 0.3 mm x64, 0.3048 x49, 0.7 x4, 0.78 x36, 0.9 x18, 1.02 x3, 2.3 x4,
    // 2.4 x2 (NPTH), 4.5 x2 = the .DRR's "Totals 182".
    CHECK(imp.stats.padsWithDrill == 69);
    CHECK(imp.stats.viasWithDrill == 113);
    {
        QMap<int, int> tools; // hole diameter in file units -> count
        int drilled = 0;
        for (const EntityId id : imp.document->drawOrder()) {
            const Entity* e = imp.document->entity(id);
            const QJsonValue d = e->extra().value(QStringLiteral("pcb.drill"));
            if (!d.isDouble())
                continue;
            ++drilled;
            const double mm = d.toDouble();
            REQUIRE(mm > 0.0);
            tools[int(std::llround(mm / (0.0254 * 1e-4)))] += 1;
        }
        CHECK(drilled == 182);
        CHECK(tools.size() == 9);
        CHECK(tools.value(118110) == 64);  // 0.3 mm
        CHECK(tools.value(120000) == 49);  // 0.3048 mm
        CHECK(tools.value(1771654) == 2);  // 4.5 mm
    }
    // What the pads state about their mask openings, measured on this board: 132
    // pads carry a paste opening (114 top + 18 bottom), 202 a solder-mask opening
    // (115 top + 18 bottom + 69 through pads), and ONE pad cancels its paste
    // opening with a manual -3.9999996 mm — the very reason the kit's .GTP has 114
    // flashes while the board has 115 top-side pads.
    CHECK(imp.stats.pasteOpenings == 132);
    CHECK(imp.stats.solderOpenings == 202);
    CHECK(imp.stats.maskOpeningsDropped == 1);
    CHECK(imp.stats.maskRuleMisses == 0); // both rules are in Rules6 and enabled
    // The pour tags are exactly the delta this pin absorbed: two named zones,
    // both imported, each with one contour.
    CHECK(pcb::zoneNames(*imp.document) == QStringList{QStringLiteral("Z1"), QStringLiteral("Z2")});
    CHECK(pcb::zoneContour(*imp.document, QStringLiteral("Z1")).size() == 12);

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(imp.document->pcbDesign(), classes, lib, matrix);
    const pcb::DrcReport rep = pcb::runDrc(*imp.document, classes, lib, matrix);
    CHECK(rep.widthChecked == 400);
    CHECK(rep.widthViolations == 0);
    // PCB-M8v — THE 113 BARRELS ARE NOW MEASURED ON BOTH LAYERS THEY JOIN. The
    // count is derived, not re-pinned: 709 objects before (each via on layer 1
    // only) + 113 vias seen a second time on layer 32 = 822, and the pairs grow
    // accordingly (131 075 → 159 904, +28 829). The violations stay at ZERO: the
    // board was clean before, and it is clean with the bottom-layer copper of the
    // barrels finally measured.
    // PCB-POURS-B — AND THE 288 POURS ARE COPPER NOW: 822 + 288 = 1110 objects,
    // 159 904 → 259 066 pairs (+99 162, every pour/foreign-copper pair on TOP and
    // BOTTOM), still ZERO violation and still 0.1016 mm at the closest pair: the
    // board sits exactly on its 4 mil rule and the pours do not move it.
    CHECK(rep.clearanceObjects == 1110);
    CHECK(rep.clearancePairs == 259066);
    CHECK(rep.poursMeasured == 288);
    CHECK(rep.clearanceViolations == 0);
    CHECK(rep.viaLayers == 113);
    CHECK(rep.minClearance == Catch::Approx(0.1016).margin(1e-5));
    CHECK(rep.padsWithStack == 0);
    CHECK(rep.clearancePerLayer == 0);
    CHECK(rep.planePads == 0);
}

TEST_CASE("pad stack: a real board's pad can be given a table and keeps it", "[padstack][ref]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("the S5M0 board kit is not on this machine (/home/lex/computer/pcbdoc-ref)");

    PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    REQUIRE(imp.document);
    Document& doc = *imp.document;

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
    const pcb::DrcReport before = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(before.clearanceViolations == 0);

    // VREG_5V.02 is a through-hole pad (layer code 74): its copper on TOP is the
    // drawing, and enlarging it there reaches the copper around it.
    const QString digest0 = queryjson::documentDigest(doc);
    SelectionSet selection;
    CommandContext ctx(doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);
    CommandProcessor::Result r =
        proc.submit(QStringLiteral("PCBPADSTACK VREG_5V.02 SIZE TOP=3.0x3.0"), true);
    REQUIRE(r.ok);
    CHECK(logOf(ctx).contains(QStringLiteral("TOP copper 3.0000 x 3.0000 mm")));

    const pcb::DrcReport after = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(after.padsWithStack == 1);
    CHECK(after.clearancePerLayer > 0);
    CHECK(after.clearanceViolations > 0); // the pad reaches copper it did not reach before
    bool named = false;
    for (const pcb::DrcViolation& v : after.violations)
        if (v.layer == 1 && v.pair == QLatin1String("pad/track"))
            named = true;
    CHECK(named);

    // RESET puts the board back where it was, to the digest.
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK VREG_5V.02 RESET"), true).ok);
    const pcb::DrcReport reset = pcb::runDrc(doc, classes, lib, matrix);
    CHECK(reset.clearanceViolations == before.clearanceViolations);
    CHECK(reset.clearancePairs == before.clearancePairs);
    CHECK(reset.minClearance == Catch::Approx(before.minClearance).margin(1e-9));
    CHECK(reset.padsWithStack == 0);
    CHECK(queryjson::documentDigest(doc) == digest0);
}

TEST_CASE("pad stack: the .PcbDoc writer refuses a table its record does not state",
          "[padstack][ref][export]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("the S5M0 board kit is not on this machine (/home/lex/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    REQUIRE(imp.document);
    Document& doc = *imp.document;
    const QString src = pcbRef("S5M0PCBA1");

    // As imported, the board exports (nothing about the pads was said by the
    // document that the file does not say).
    const PcbDocWriteResult clean =
        exportPcbDoc(doc, src, dir.filePath(QStringLiteral("clean.PcbDoc")));
    CHECK(clean.ok);
    CHECK(clean.error.isEmpty());

    // Give one pad a table the Pads6 bytes cannot state: the export must REFUSE
    // by name instead of shipping a file that contradicts the board.
    SelectionSet selection;
    CommandContext ctx(doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK VREG_5V.02 SIZE TOP=1.8x1.8"), true).ok);

    const QString out = dir.filePath(QStringLiteral("edited.PcbDoc"));
    const PcbDocWriteResult edited = exportPcbDoc(doc, src, out);
    CHECK(!edited.ok);
    CHECK(edited.error.contains(QStringLiteral("per-layer")));
    CHECK(edited.error.contains(QStringLiteral("PCBPADSTACK")));
    CHECK(!QFileInfo::exists(out)); // a refused export leaves no file behind

    // RESET removes what had no carrier, and the export goes through again.
    REQUIRE(proc.submit(QStringLiteral("PCBPADSTACK VREG_5V.02 RESET"), true).ok);
    const PcbDocWriteResult again =
        exportPcbDoc(doc, src, dir.filePath(QStringLiteral("again.PcbDoc")));
    CHECK(again.ok);
    CHECK(again.outDigest == clean.outDigest); // byte for byte the same board
}
