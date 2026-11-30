#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QStringList>
#include <QTemporaryDir>

#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/Drc.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// M5b — the CLEARANCE MATRIX: one distance per PAIR of object types, optionally
// restricted to a layer (the second of the three gaps R1 left open against
// KiCad 9; see docs/manques-altium-vs-kicad9-2026-11-29.md).
//
// Every claim here is built so that it can FAIL:
//   * PER PAIR: for each of the six pairs the matrix names, a geometry built at
//     a gap BELOW the matrix distance is detected and one ABOVE it is not — and
//     the same violating geometry with no matrix produces nothing, so the matrix
//     is what detects it;
//   * PER LAYER: the same pair at the same distance gets two different verdicts
//     on two layers, an entry restricted to a KIND covers both outer layers
//     without being duplicated, and an exact-layer entry outranks a kind;
//   * THE MESSAGE names the pair ("pad/track"), not only a distance;
//   * THE CHAIN: a board whose own Clearance rule answers is NEVER re-answered
//     by the matrix — on the two reference boards a matrix that would demand
//     5 mm changes nothing at all (0 violation, 0 pair from the matrix, closest
//     pair still 4 mil);
//   * THE DOCUMENT keeps the matrix, and a write that is not about the matrix
//     does not erase it.
//
// The reference boards live outside the repository; those cases SKIP when they
// are absent, they never go red.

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

// The radius each object type adds around its core: a circle's radius, or half
// the stroke width of a track / fill. The test builds geometry by CORE distance
// so the resulting clearance is exact and can be stated in millimetres.
double radiusOf(pcb::ClearanceObject o)
{
    switch (o) {
    case pcb::ClearanceObject::Pad:
        return 0.5;
    case pcb::ClearanceObject::Via:
        return 0.3;
    case pcb::ClearanceObject::Track:
    case pcb::ClearanceObject::Fill:
        return 0.1;
    }
    return 0.1;
}

// One copper object of the given type whose CORE lies on y = coreY, spanning x
// in [-2, 2] so two objects placed this way always face each other.
EntityId addObject(Document& doc, pcb::ClearanceObject type, const QString& net, int layer,
                   double coreY)
{
    const QString role = pcb::clearanceObjectName(type);
    std::unique_ptr<Entity> e;
    if (type == pcb::ClearanceObject::Pad || type == pcb::ClearanceObject::Via) {
        auto c = std::make_unique<CircleEntity>(Vec2d{0.0, coreY}, radiusOf(type));
        c->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("U1"));
        c->setExtraValue(QStringLiteral("pcb.pad"),
                         QStringLiteral("%1").arg(type == pcb::ClearanceObject::Pad ? 1 : 2));
        e = std::move(c);
    } else {
        std::vector<PolyVertex> verts{PolyVertex{Vec2d{-2.0, coreY}, 0.0},
                                      PolyVertex{Vec2d{2.0, coreY}, 0.0}};
        auto p = std::make_unique<PolylineEntity>(std::move(verts), false);
        p->setWidth(2.0 * radiusOf(type));
        e = std::move(p);
    }
    e->setExtraValue(QStringLiteral("pcb.role"), role);
    e->setExtraValue(QStringLiteral("pcb.net"), net);
    e->setExtraValue(QStringLiteral("pcb.layer"), layer);
    return doc.addEntity(std::move(e));
}

// Two objects of the given types, on `layer`, whose clearance is EXACTLY `gap`:
// A's core on y = 0, B's core on y = gap + radius(A) + radius(B).
Document boardOf(pcb::ClearanceObject a, pcb::ClearanceObject b, int layer, double gap)
{
    Document doc;
    OpenTx tx(doc);
    addObject(doc, a, QStringLiteral("NET_A"), layer, 0.0);
    addObject(doc, b, QStringLiteral("NET_B"), layer, gap + radiusOf(a) + radiusOf(b));
    return doc;
}

pcb::DrcReport runClean(const Document& doc, const pcb::ClearanceMatrix& matrix)
{
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib; // no rule at all: the matrix is the only thing that can answer
    return pcb::runDrc(doc, classes, lib, matrix);
}

QString pairName(pcb::ClearanceObject a, pcb::ClearanceObject b)
{
    return pcb::ClearanceEntry{a, b, 0.0, 0, QString()}.pair();
}

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Rig() { registerBuiltinCommands(processor); }
    bool run(const QString& s) { return processor.submit(s, true).ok; }
    void clear() { ctx.clearMessages(); }
    QString log() const
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out.join(QLatin1Char('\n'));
    }
};

} // namespace

TEST_CASE("PCB clearance matrix: every named pair is detected when it violates and spared at the margin",
          "[pcb][clearance]")
{
    // The six pairs the Altium Clearance matrix carries (plus pad/fill, which is
    // the same table one type further: the vocabulary is the reader's, so a
    // fifth type costs one entry, not a second typology).
    const struct {
        pcb::ClearanceObject a;
        pcb::ClearanceObject b;
    } pairs[] = {{pcb::ClearanceObject::Pad, pcb::ClearanceObject::Pad},
                 {pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track},
                 {pcb::ClearanceObject::Pad, pcb::ClearanceObject::Via},
                 {pcb::ClearanceObject::Track, pcb::ClearanceObject::Track},
                 {pcb::ClearanceObject::Track, pcb::ClearanceObject::Via},
                 {pcb::ClearanceObject::Via, pcb::ClearanceObject::Via},
                 {pcb::ClearanceObject::Pad, pcb::ClearanceObject::Fill}};

    const double required = 0.20; // mm, the distance the matrix asks of every pair
    pcb::ClearanceMatrix matrix;
    for (const auto& p : pairs)
        matrix.set(p.a, p.b, required);

    CHECK(matrix.size() == int(std::size(pairs)));

    for (const auto& p : pairs) {
        const QString pair = pairName(p.a, p.b);

        SECTION("a geometry below the matrix distance is a violation, and names its pair")
        {
            const Document doc = boardOf(p.a, p.b, 1, 0.12);
            const pcb::DrcReport rep = runClean(doc, matrix);
            INFO("pair " << pair.toStdString() << " gap 0.1200 mm, required 0.2000 mm");
            CHECK(rep.clearancePairs == 1);
            CHECK(rep.clearanceViolations == 1);
            CHECK(rep.matrixPairs == 1); // the matrix is where the distance came from
            REQUIRE(rep.violations.size() == 1);
            CHECK(rep.violations.front().pair == pair);
            CHECK(rep.violations.front().fromMatrix);
            CHECK(rep.violations.front().rule.isEmpty());
            CHECK(rep.violations.front().measured == Catch::Approx(0.12).margin(1e-9));
            CHECK(rep.violations.front().required == Catch::Approx(required).epsilon(1e-12));
        }

        SECTION("a geometry above the matrix distance is not a violation")
        {
            const Document doc = boardOf(p.a, p.b, 1, 0.26);
            const pcb::DrcReport rep = runClean(doc, matrix);
            INFO("pair " << pair.toStdString() << " gap 0.2600 mm, required 0.2000 mm");
            CHECK(rep.clearancePairs == 1);
            CHECK(rep.clearanceViolations == 0);
            CHECK(rep.matrixPairs == 1);
            CHECK(rep.violations.empty());
            // The pair is still measured — it is the closest one on that board.
            CHECK(rep.minClearance == Catch::Approx(0.26).margin(1e-9));
            CHECK(rep.minClearancePair == pair);
        }

        SECTION("with no matrix the same violating geometry is not measured at all")
        {
            const Document doc = boardOf(p.a, p.b, 1, 0.12);
            const pcb::DrcReport rep = runClean(doc, pcb::ClearanceMatrix());
            INFO("pair " << pair.toStdString() << " with no Clearance rule and no matrix");
            CHECK(rep.clearanceViolations == 0);
            CHECK(rep.matrixPairs == 0);
            CHECK(rep.violations.empty());
        }
    }

    // The table, as it reads in the report: one line per pair, both verdicts.
    QString table = QStringLiteral("pair | violating geometry | margin geometry\n");
    for (const auto& p : pairs) {
        const pcb::DrcReport bad = runClean(boardOf(p.a, p.b, 1, 0.12), matrix);
        const pcb::DrcReport good = runClean(boardOf(p.a, p.b, 1, 0.26), matrix);
        table += QStringLiteral("%1 | %2 | %3\n")
                     .arg(pairName(p.a, p.b),
                          bad.clearanceViolations == 1 ? QStringLiteral("detected")
                                                       : QStringLiteral("MISSED"),
                          good.clearanceViolations == 0 ? QStringLiteral("spared")
                                                        : QStringLiteral("FALSE POSITIVE"));
    }
    INFO(table.toStdString());
    CHECK_FALSE(table.contains(QLatin1String("MISSED")));
    CHECK_FALSE(table.contains(QLatin1String("FALSE POSITIVE")));
}

TEST_CASE("PCB clearance matrix: the same pair, two layers, two verdicts", "[pcb][clearance]")
{
    // One pair, three answers, and none of them duplicates the whole matrix:
    //   surface layers (TOP and BOTTOM) → 0.30 mm
    //   inner layers                    → 0.10 mm
    //   an exact layer (TOP)            → 0.05 mm, which outranks the kind.
    pcb::ClearanceMatrix matrix;
    matrix.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 0.30, 0, QStringLiteral("surface"));
    matrix.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 0.10, 0, QStringLiteral("inner"));
    matrix.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 0.05, 1);
    CHECK(matrix.size() == 3); // three entries, not three copies of a table

    const double gap = 0.25; // above 0.10 (inner) and 0.05 (TOP), below 0.30 (surface)

    SECTION("TOP: the exact-layer entry wins over the kind")
    {
        const pcb::DrcReport rep =
            runClean(boardOf(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 1, gap),
                     matrix);
        CHECK(rep.clearanceViolations == 0);
        CHECK(rep.matrixPairs == 1);
    }
    SECTION("BOTTOM: the surface KIND covers it without a second entry")
    {
        const pcb::DrcReport rep =
            runClean(boardOf(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 32, gap),
                     matrix);
        REQUIRE(rep.clearanceViolations == 1);
        CHECK(rep.violations.front().required == Catch::Approx(0.30).epsilon(1e-12));
        CHECK(rep.violations.front().layer == 32);
        CHECK(rep.violations.front().pair == QLatin1String("pad/track"));
    }
    SECTION("an inner layer: the other verdict on the SAME distance")
    {
        const pcb::DrcReport rep =
            runClean(boardOf(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 2, gap),
                     matrix);
        CHECK(rep.clearanceViolations == 0);
    }

    // And the resolution lattice itself, on the model: exact > kind > any, with a
    // tie at the winning rung reported rather than averaged.
    const pcb::ClearanceMatrix::Match onTop =
        matrix.resolve(pcb::ClearanceObject::Track, pcb::ClearanceObject::Pad, 1);
    REQUIRE(onTop.found);
    CHECK(onTop.specificity == 3);
    CHECK(onTop.mm == Catch::Approx(0.05).epsilon(1e-12));
    const pcb::ClearanceMatrix::Match onBottom =
        matrix.resolve(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 32);
    REQUIRE(onBottom.found);
    CHECK(onBottom.specificity == 2);
    CHECK(onBottom.mm == Catch::Approx(0.30).epsilon(1e-12));
    CHECK(onBottom.layerKind == QLatin1String("surface"));
    const pcb::ClearanceMatrix::Match nowhere =
        matrix.resolve(pcb::ClearanceObject::Via, pcb::ClearanceObject::Via, 1);
    CHECK_FALSE(nowhere.found); // no entry and no default: not answered, not zero

    // A pair the matrix does not name, with an explicit default.
    matrix.hasDefault = true;
    matrix.defaultMm = 0.15;
    const pcb::ClearanceMatrix::Match viaVia =
        matrix.resolve(pcb::ClearanceObject::Via, pcb::ClearanceObject::Via, 1);
    REQUIRE(viaVia.found);
    CHECK(viaVia.fromDefault);
    CHECK(viaVia.mm == Catch::Approx(0.15).epsilon(1e-12));

    // Two entries of the same pair at the same rung: no winner, both named.
    pcb::ClearanceMatrix tie;
    tie.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 0.2, 0, QStringLiteral("surface"));
    tie.set(pcb::ClearanceObject::Track, pcb::ClearanceObject::Pad, 0.4, 0, QStringLiteral("surface"));
    const pcb::ClearanceMatrix::Match tied =
        tie.resolve(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 1);
    CHECK(tied.found);
    CHECK(tied.conflict);
    CHECK(tied.mm == 0.0); // never averaged into 0.3
    CHECK(tied.tied.size() == 2);
}

TEST_CASE("PCB clearance matrix: a violation names the pair, not only a distance", "[pcb][clearance]")
{
    pcb::ClearanceMatrix matrix;
    matrix.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 0.20);
    const pcb::DrcReport rep =
        runClean(boardOf(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 1, 0.12), matrix);
    REQUIRE(rep.clearanceViolations == 1);

    const QString text = pcb::drcToText(rep, QStringLiteral("synthetic board"));
    INFO(text.toStdString());
    CHECK(text.contains(QLatin1String("clearance pad/track 0.120000 mm < 0.200000 mm")));
    CHECK(text.contains(QLatin1String("the clearance matrix")));
    // The header says it too: the closest pair is named by its types, and the
    // matrix is not hidden behind the rule.
    CHECK(text.contains(QLatin1String("closest    0.1200 mm")));
    CHECK(text.contains(QLatin1String("pad/track pair, layer 1")));
    CHECK(text.contains(QLatin1String("1 pair(s) from the clearance matrix")));
}

TEST_CASE("PCB clearance matrix: it is the LAST link, a board's own rule is never re-answered",
          "[pcb][clearance]")
{
    // A matrix that would demand 5 mm everywhere: if it could speak on a board
    // whose Clearance rule already answered, every pair on the board would be a
    // violation. It speaks on none of them — that is what "last link" means, and
    // it is the non-regression of S6/M5a in one number.
    pcb::ClearanceMatrix greedy;
    greedy.hasDefault = true;
    greedy.defaultMm = 5.0;
    for (pcb::ClearanceObject a : {pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track,
                                  pcb::ClearanceObject::Via})
        for (pcb::ClearanceObject b : {pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track,
                                      pcb::ClearanceObject::Via})
            greedy.set(a, b, 5.0);

    for (const char* board : {"S5M0PCBA1", "S5M0PCBB1"}) {
        if (!haveBoard(board)) {
            SKIP(std::string("reference board not linked: ") + board);
        }
        const PcbDocImportResult imp = importPcbDoc(pcbRef(board));
        REQUIRE(imp.ok);

        const pcb::DrcReport plain = pcb::runDrc(*imp.document, imp.classSet, imp.ruleLibrary);
        const pcb::DrcReport withMatrix =
            pcb::runDrc(*imp.document, imp.classSet, imp.ruleLibrary, greedy);

        INFO("board " << board);
        CHECK(withMatrix.clearanceViolations == 0);
        CHECK(withMatrix.widthViolations == 0);
        CHECK(withMatrix.matrixPairs == 0); // not one pair fell through to it
        CHECK(withMatrix.minClearance == Catch::Approx(0.1016).margin(2.6e-5));
        CHECK(withMatrix.minClearancePair == plain.minClearancePair);
        CHECK(withMatrix.clearancePairs == plain.clearancePairs);
        CHECK(withMatrix.violations.empty());
        CHECK(withMatrix.clearanceRule == QLatin1String("Clearance"));
        CHECK(withMatrix.clearanceRuleSet == QLatin1String(pcb::kAltiumImportSetName));
    }
}

TEST_CASE("PCB clearance matrix: the document keeps it, and a rules-only write does not erase it",
          "[pcb][clearance]")
{
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::RuleSet board;
    board.name = QStringLiteral("board");
    board.priority = 1;
    board.applied = true;
    REQUIRE(lib.add(board));

    pcb::ClearanceMatrix matrix;
    matrix.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 0.2);
    matrix.set(pcb::ClearanceObject::Via, pcb::ClearanceObject::Via, 0.3, 0, QStringLiteral("inner"));
    matrix.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Pad, 0.25, 32);
    matrix.hasDefault = true;
    matrix.defaultMm = 0.15;

    // A document with NO matrix keeps the exact shape written before M5b: the key
    // is absent, not empty.
    const QJsonObject bare = pcb::pcbDesignToJson(classes, lib);
    CHECK(bare.value(QStringLiteral("clearanceMatrix")).isUndefined());

    const QJsonObject withMatrix = pcb::pcbDesignToJson(classes, lib, matrix);
    REQUIRE(withMatrix.contains(QStringLiteral("clearanceMatrix")));
    CHECK(withMatrix.value(QStringLiteral("version")).toInt() == 2); // the .vkd shape did not move

    pcb::NetClassSet c2;
    pcb::RuleLibrary l2;
    pcb::ClearanceMatrix m2;
    pcb::pcbDesignFromJson(withMatrix, c2, l2, m2);
    CHECK(m2.size() == matrix.size());
    CHECK(m2.hasDefault);
    CHECK(m2.defaultMm == Catch::Approx(0.15).epsilon(1e-12));
    CHECK(m2.describe() == matrix.describe());
    // Layer restrictions survived as themselves, not as bare distances.
    const pcb::ClearanceEntry* inner =
        m2.find(pcb::ClearanceObject::Via, pcb::ClearanceObject::Via, 0, QStringLiteral("inner"));
    REQUIRE(inner);
    CHECK(inner->specificity() == 2);
    const pcb::ClearanceEntry* bottom =
        m2.find(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Pad, 32);
    REQUIRE(bottom);
    CHECK(bottom->specificity() == 3);

    // And through a real .vkd.
    Document doc;
    doc.setPcbDesign(withMatrix);
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("matrix.vkd"));
    QString error;
    REQUIRE(NativeStore::save(doc, path, error));
    const std::unique_ptr<Document> back = NativeStore::load(path, error);
    REQUIRE(back);
    pcb::NetClassSet c3;
    pcb::RuleLibrary l3;
    pcb::ClearanceMatrix m3;
    pcb::pcbDesignFromJson(back->pcbDesign(), c3, l3, m3);
    CHECK(m3.describe() == matrix.describe());

    // A rules-only write (the path every RULESET verb takes) must carry the
    // matrix through untouched — this is the erasure this test exists to catch.
    Rig rig;
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));
    REQUIRE(rig.run(QStringLiteral("RULESET APPLY board")));
    pcb::NetClassSet c4;
    pcb::RuleLibrary l4;
    pcb::ClearanceMatrix m4;
    pcb::pcbDesignFromJson(rig.doc.pcbDesign(), c4, l4, m4);
    CHECK(m4.describe() == matrix.describe());
}

TEST_CASE("PCB clearance matrix: PCBCLEARANCE authors it and PCBDRC is what enforces it",
          "[pcb][clearance]")
{
    Rig rig;
    {
        OpenTx tx(rig.doc);
        // pad at the origin, track 0.12 mm away: a pad/track breach if 0.20 is asked
        addObject(rig.doc, pcb::ClearanceObject::Pad, QStringLiteral("NET_A"), 1, 0.0);
        addObject(rig.doc, pcb::ClearanceObject::Track, QStringLiteral("NET_B"), 1,
                  0.12 + radiusOf(pcb::ClearanceObject::Pad) + radiusOf(pcb::ClearanceObject::Track));
    }

    // No design model yet: an empty one is written with the matrix.
    REQUIRE(rig.run(QStringLiteral("PCBCLEARANCE SET pad/track 0.20")));
    CHECK(rig.log().contains(QLatin1String("pad/track  0.2000 mm  on any layer")));
    CHECK(rig.log().contains(QLatin1String("1 entr(ies) in the matrix")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLEARANCE")));
    CHECK(rig.log().contains(QLatin1String("pad/track")));
    CHECK(rig.log().contains(QLatin1String("no default")));

    // The DRC on the open board reads the matrix and names the pair.
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBDRC")));
    const QString log = rig.log();
    INFO(log.toStdString());
    CHECK(log.contains(QLatin1String("clearance pad/track")));
    CHECK(log.contains(QLatin1String("required by the clearance matrix")));
    CHECK(log.contains(QLatin1String("1 violation(s)")));

    // A second entry, restricted to a kind, does not disturb the first: two keys.
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLEARANCE SET pad/pad 0.30 KIND surface")));
    CHECK(rig.log().contains(QLatin1String("pad/pad  0.3000 mm  on surface layers")));
    CHECK(rig.log().contains(QLatin1String("2 entr(ies) in the matrix")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLEARANCE CLEAR pad/track")));
    CHECK(rig.log().contains(QLatin1String("1 entr(ies) of pad/track on any layer removed")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLEARANCE CLEAR ALL")));
    CHECK(rig.log().contains(QLatin1String("1 entr(ies) removed")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLEARANCE")));
    CHECK(rig.log().contains(QLatin1String("Clearance matrix: none")));

    // A pair that is not a pair, and a restriction that is not one, are refused
    // BY NAME — a typo must not silently set nothing. (A command that explains
    // its refusal is allowed to end there: the message IS the verdict, so what
    // is asserted is the message and the state left behind, not the return.)
    rig.clear();
    rig.run(QStringLiteral("PCBCLEARANCE SET pad 0.2"));
    CHECK(rig.log().contains(QLatin1String("is not a pair")));
    rig.clear();
    rig.run(QStringLiteral("PCBCLEARANCE SET pad/track 0.2 KIND middle"));
    CHECK(rig.log().contains(QLatin1String("is not a layer kind")));
    rig.clear();
    rig.run(QStringLiteral("PCBCLEARANCE DEFAULT -1"));
    CHECK(rig.log().contains(QLatin1String("is not a distance")));

    // Nothing was written by any of the three.
    rig.clear();
    rig.run(QStringLiteral("PCBCLEARANCE"));
    CHECK(rig.log().contains(QLatin1String("Clearance matrix: none")));
}
