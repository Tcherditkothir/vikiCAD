#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "pcb/DesignRules.h"
#include "pcb/Drc.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// M5a — reusable rule sets with a global priority between sets (the first of
// the three gaps R1 left open against KiCad 9; see
// docs/manques-altium-vs-kicad9-2026-11-29.md).
//
// The claims are tested where they can FAIL:
//   * the model: two rules of the SAME specificity in two sets are decided by
//     the SET priority, the loser is named, and inverting the priorities
//     inverts the winner — never an average, never file order;
//   * the formats: export → import → export is byte-identical and the sha256 of
//     the rules is the same number on both sides (the two-document proof);
//   * the document: the .vkd carries `ruleSets` and still hands an S6 build the
//     flat `rules` array, and a .vkd that has only the flat array is lifted
//     into one set named "board";
//   * the two real boards: the 37/38 rules land in the set `altium-import`, and
//     PCBDRC through the library stays at ZERO violations, naming the set it
//     resolved in.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

bool haveBoard(const char* board) { return QFileInfo::exists(pcbRef(board)); }

pcb::DesignRule clearanceRule(const QString& name, int priority, const QString& gap)
{
    pcb::DesignRule r;
    r.kind = QStringLiteral("Clearance");
    r.name = name;
    r.priority = priority;
    r.netScope = QStringLiteral("DifferentNets");
    r.scope1 = QStringLiteral("All");
    r.scope2 = QStringLiteral("All");
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"), gap));
    return r;
}

pcb::RuleSet setOf(const QString& name, int priority, const pcb::DesignRule& rule,
                   bool applied = true)
{
    pcb::RuleSet s;
    s.name = name;
    s.priority = priority;
    s.applied = applied;
    s.source = QStringLiteral("test");
    s.rules.rules.push_back(rule);
    return s;
}

pcb::ScopeSubject anyPad()
{
    pcb::ScopeSubject s;
    s.net = QStringLiteral("SIG");
    s.isPad = true;
    return s;
}

// Two sets naming the same kind at the same per-rule priority with different
// GAPs: the only thing that can decide between them is the set priority.
struct TwoSets {
    pcb::RuleLibrary lib;
    TwoSets(int priorityA, int priorityB)
    {
        lib.add(setOf(QStringLiteral("A"), priorityA,
                      clearanceRule(QStringLiteral("GAP_A"), 1, QStringLiteral("4mil"))));
        lib.add(setOf(QStringLiteral("B"), priorityB,
                      clearanceRule(QStringLiteral("GAP_B"), 1, QStringLiteral("8mil"))));
    }
};

} // namespace

TEST_CASE("PCB rule sets: the library keeps its sets apart and refuses a duplicate name",
          "[pcb][ruleset]")
{
    pcb::RuleLibrary lib;
    CHECK(lib.empty());
    CHECK(lib.byName(QStringLiteral("A")) == nullptr);
    CHECK(lib.names().isEmpty());

    QString error;
    CHECK(lib.add(setOf(QStringLiteral("A"), 1, clearanceRule(QStringLiteral("r1"), 1,
                                                             QStringLiteral("4mil"))),
                  &error));
    CHECK(error.isEmpty());

    // A second set of the same name would make every report ambiguous about
    // which one is meant: it is refused, and the error names the collision.
    error.clear();
    CHECK_FALSE(lib.add(setOf(QStringLiteral(" A "), 2, clearanceRule(QStringLiteral("r2"), 1,
                                                                     QStringLiteral("6mil"))),
                        &error));
    CHECK(error.contains(QLatin1String("'A'")));

    error.clear();
    CHECK_FALSE(lib.add(setOf(QStringLiteral("  "), 1, clearanceRule(QStringLiteral("r3"), 1,
                                                                    QStringLiteral("6mil"))),
                        &error));
    CHECK(error.contains(QLatin1String("name")));

    CHECK(lib.size() == 1);
    CHECK(lib.appliedCount() == 1);
    CHECK(lib.ruleCount() == 1);
    CHECK(lib.names() == QStringList{QStringLiteral("A")});

    // A staged set exists, is listed, and is NOT in force.
    pcb::RuleSet staged = setOf(QStringLiteral("staged"), 1,
                                clearanceRule(QStringLiteral("GAP_S"), 1, QStringLiteral("2mil")),
                                /*applied=*/false);
    REQUIRE(lib.add(staged));
    CHECK(lib.size() == 2);
    CHECK(lib.appliedCount() == 1);
    CHECK(lib.ruleCount() == 2);         // every set
    CHECK(lib.ruleCount(/*appliedOnly=*/true) == 1);

    const pcb::RuleResolution res = lib.resolve(QStringLiteral("Clearance"), anyPad());
    CHECK(res.found);
    CHECK(res.ruleName == QLatin1String("r1"));
    CHECK(res.ruleSet == QLatin1String("A"));
    // The staged rule is not even a candidate.
    CHECK_FALSE(res.candidates.contains(QStringLiteral("GAP_S")));
}

TEST_CASE("PCB rule sets: specificity first, then the set priority names the winner",
          "[pcb][ruleset]")
{
    SECTION("equal specificity in two sets: the lower set priority wins and the loser is named")
    {
        TwoSets two(/*priorityA=*/1, /*priorityB=*/2);
        const pcb::RuleResolution res = two.lib.resolve(QStringLiteral("Clearance"), anyPad());
        REQUIRE(res.found);
        CHECK_FALSE(res.conflict);
        CHECK(res.ruleName == QLatin1String("GAP_A"));
        CHECK(res.ruleSet == QLatin1String("A"));
        CHECK(res.setPriority == 1);
        CHECK(res.setDecided); // it is the SET priority that decided
        CHECK(res.priority == 1); // ... the per-rule priority of both was the same
        // The rule that lost is NAMED. Nothing is averaged into 6 mil.
        CHECK(res.overridden == QStringList{QStringLiteral("GAP_B [B]")});
        CHECK(res.tiedSets.isEmpty());
    }

    SECTION("inverting the set priorities inverts the winner")
    {
        TwoSets two(/*priorityA=*/2, /*priorityB=*/1);
        const pcb::RuleResolution res = two.lib.resolve(QStringLiteral("Clearance"), anyPad());
        REQUIRE(res.found);
        CHECK_FALSE(res.conflict);
        CHECK(res.ruleName == QLatin1String("GAP_B"));
        CHECK(res.ruleSet == QLatin1String("B"));
        CHECK(res.setPriority == 1);
        CHECK(res.setDecided);
        CHECK(res.overridden == QStringList{QStringLiteral("GAP_A [A]")});
    }

    SECTION("equal set priorities: no honest winner — both axes are named")
    {
        TwoSets two(1, 1);
        const pcb::RuleResolution res = two.lib.resolve(QStringLiteral("Clearance"), anyPad());
        REQUIRE(res.found);
        CHECK(res.conflict);
        CHECK(res.ruleName.isEmpty());
        CHECK(res.setDecided == false);
        CHECK(res.tiedSets == (QStringList{QStringLiteral("A"), QStringLiteral("B")}));
        CHECK(res.tied == (QStringList{QStringLiteral("GAP_A"), QStringLiteral("GAP_B")}));
    }

    SECTION("a per-rule priority still beats the set priority of another set")
    {
        // Specificity comes FIRST: set B carries a more specific RULE (priority
        // 1) than set A's rule (priority 2), so B wins even though A's set
        // outranks B's. The set priority never overrides a rule priority.
        pcb::RuleLibrary lib;
        lib.add(setOf(QStringLiteral("A"), 1, clearanceRule(QStringLiteral("GAP_A"), 2,
                                                            QStringLiteral("4mil"))));
        lib.add(setOf(QStringLiteral("B"), 9, clearanceRule(QStringLiteral("GAP_B"), 1,
                                                            QStringLiteral("8mil"))));
        const pcb::RuleResolution res = lib.resolve(QStringLiteral("Clearance"), anyPad());
        REQUIRE(res.found);
        CHECK(res.ruleName == QLatin1String("GAP_B"));
        CHECK(res.ruleSet == QLatin1String("B"));
        CHECK(res.priority == 1);
        CHECK_FALSE(res.setDecided); // phase 1 already answered
        CHECK(res.overridden.isEmpty());
    }

    SECTION("a tie INSIDE a set stays a tie; the set priority does not paper over it")
    {
        pcb::RuleLibrary lib;
        pcb::RuleSet a;
        a.name = QStringLiteral("A");
        a.priority = 1;
        a.rules.rules.push_back(clearanceRule(QStringLiteral("GAP_A1"), 1, QStringLiteral("4mil")));
        a.rules.rules.push_back(clearanceRule(QStringLiteral("GAP_A2"), 1, QStringLiteral("5mil")));
        lib.add(a);
        lib.add(setOf(QStringLiteral("B"), 2, clearanceRule(QStringLiteral("GAP_B"), 1,
                                                            QStringLiteral("8mil"))));

        const pcb::RuleResolution res = lib.resolve(QStringLiteral("Clearance"), anyPad());
        REQUIRE(res.found);
        // A wins on set priority — but A does not know which of its own rules it
        // means, so the answer is still a conflict, named on both counts.
        CHECK(res.setDecided);
        CHECK(res.ruleSet == QLatin1String("A"));
        CHECK(res.conflict);
        CHECK(res.tied == (QStringList{QStringLiteral("GAP_A1"), QStringLiteral("GAP_A2")}));
        CHECK(res.overridden == QStringList{QStringLiteral("GAP_B [B]")});
    }

    SECTION("S6 behaviour is unchanged when there is one set")
    {
        // The same library route must give exactly what DesignRuleSet::resolve
        // gave before rule sets existed.
        pcb::DesignRuleSet flat;
        flat.rules.push_back(clearanceRule(QStringLiteral("GAP_X"), 3, QStringLiteral("4mil")));
        flat.rules.push_back(clearanceRule(QStringLiteral("GAP_Y"), 1, QStringLiteral("6mil")));
        const pcb::RuleResolution before = flat.resolve(QStringLiteral("Clearance"), anyPad());

        pcb::RuleLibrary lib;
        lib.add(setOf(QStringLiteral("board"), 1, pcb::DesignRule{}));
        lib.sets.front().rules = flat;
        const pcb::RuleResolution after = lib.resolve(QStringLiteral("Clearance"), anyPad());

        CHECK(after.found == before.found);
        CHECK(after.ruleName == before.ruleName);
        CHECK(after.priority == before.priority);
        CHECK(after.tied == before.tied);
        CHECK(after.conflict == before.conflict);
        CHECK(after.ruleSet == QLatin1String("board"));
    }
}

TEST_CASE("PCB rule sets: export → import → export is the same bytes and the same hash",
          "[pcb][ruleset]")
{
    pcb::RuleSet original;
    original.name = QStringLiteral("house-rules");
    original.priority = 3;
    original.source = QStringLiteral("Altium .PcbDoc: Rules6");
    original.rules.rules.push_back(clearanceRule(QStringLiteral("Clearance"), 1,
                                                 QStringLiteral("4mil")));
    pcb::DesignRule width;
    width.kind = QStringLiteral("Width");
    width.name = QStringLiteral("Width");
    width.priority = 1;
    width.scope1 = QStringLiteral("All");
    width.scope2 = QStringLiteral("All");
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MINLIMIT"), QStringLiteral("4mil")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"), QStringLiteral("1500mil")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFERWIDTH"), QStringLiteral("6000")));
    original.rules.rules.push_back(width);
    // A rule whose scope the model does NOT evaluate must survive the round
    // trip whole — export is a carrier, not a filter.
    pcb::DesignRule bga;
    bga.kind = QStringLiteral("FanoutControl");
    bga.name = QStringLiteral("Fanout_BGA");
    bga.priority = 1;
    bga.enabled = false;
    bga.scope1 = QStringLiteral("IsBGA");
    bga.scope2 = QStringLiteral("All");
    bga.params.push_back(
        pcb::makeRuleParam(QStringLiteral("FANOUTSTYLE"), QStringLiteral("BGA")));
    original.rules.rules.push_back(bga);

    pcb::RuleLibrary libOfOriginal;
    REQUIRE(libOfOriginal.add(original));
    const QString hashBefore = libOfOriginal.rulesHash(QStringLiteral("house-rules"));
    REQUIRE(hashBefore.size() == 64);

    const QByteArray text = pcb::ruleSetExportText(original);
    REQUIRE(text.startsWith("{\n"));
    REQUIRE(text.endsWith("\n"));

    pcb::RuleSet back;
    QString error;
    REQUIRE(pcb::ruleSetImportText(text, back, &error));
    CHECK(error.isEmpty());
    CHECK(back.name == original.name);
    CHECK(back.priority == original.priority);
    CHECK(back.source == original.source);
    REQUIRE(back.rules.size() == 3);
    // The typing is recomputed from the raw text: the reloaded rule measures the
    // same millimetres, and the one bare number is still NOT a length.
    CHECK(back.rules.byName(QStringLiteral("Clearance"))->mm(QStringLiteral("GAP"), -1.0)
          == Catch::Approx(0.1016).epsilon(1e-9));
    CHECK(back.rules.byName(QStringLiteral("Width"))->mm(QStringLiteral("MAXLIMIT"), -1.0)
          == Catch::Approx(38.1).epsilon(1e-9));
    CHECK(back.rules.byName(QStringLiteral("Width"))->param(QStringLiteral("PREFERWIDTH"))->isLength
          == false);
    CHECK_FALSE(back.rules.byName(QStringLiteral("Fanout_BGA"))->enabled);
    CHECK(back.rules.byName(QStringLiteral("Fanout_BGA"))->scope1 == QLatin1String("IsBGA"));

    // The hash of the rules is the SAME NUMBER before and after — that is the
    // proof the two documents are compared on.
    pcb::RuleLibrary libOfBack;
    REQUIRE(libOfBack.add(back));
    CHECK(libOfBack.rulesHash(QStringLiteral("house-rules")) == hashBefore);

    // And a re-export is byte-identical: no timestamp, no reordering, no
    // reformatting drift.
    CHECK(pcb::ruleSetExportText(back) == text);

    // A file that is not a ruleset is refused BY NAME, not silently taken.
    error.clear();
    CHECK_FALSE(pcb::ruleSetImportText(QByteArray("{\"rules\":[]}"), back, &error));
    CHECK(error.contains(QLatin1String("format")));
    error.clear();
    CHECK_FALSE(pcb::ruleSetImportText(QByteArray("not json at all"), back, &error));
    CHECK((error.contains(QLatin1String("ruleset")) || error.contains(QLatin1String("json"))));
}

TEST_CASE("PCB rule sets: the .vkd carries the sets and still reads as S6 flat rules",
          "[pcb][ruleset]")
{
    pcb::NetClassSet classes;
    pcb::NetClass power;
    power.name = QStringLiteral("Power");
    power.code = 0;
    power.kind = pcb::ClassKind::Net;
    power.members = QStringList{QStringLiteral("GND")};
    classes.classes.push_back(power);

    pcb::RuleLibrary lib;
    REQUIRE(lib.add(setOf(QStringLiteral("A"), 1,
                          clearanceRule(QStringLiteral("GAP_A"), 1, QStringLiteral("4mil")))));
    REQUIRE(lib.add(setOf(QStringLiteral("B"), 2,
                          clearanceRule(QStringLiteral("GAP_B"), 1, QStringLiteral("8mil")))));

    const QJsonObject design = pcb::pcbDesignToJson(classes, lib);
    CHECK(design.value(QStringLiteral("version")).toInt() == 2);
    CHECK(design.value(QStringLiteral("ruleSets")).toArray().size() == 2);
    // The flat array S6 reads is the union of the sets, in set-priority order.
    const QJsonArray flat = design.value(QStringLiteral("rules")).toArray();
    REQUIRE(flat.size() == 2);
    CHECK(flat.at(0).toObject().value(QStringLiteral("name")).toString() == QLatin1String("GAP_A"));
    CHECK(flat.at(1).toObject().value(QStringLiteral("name")).toString() == QLatin1String("GAP_B"));

    // Back through the library reader.
    pcb::NetClassSet c2;
    pcb::RuleLibrary l2;
    pcb::pcbDesignFromJson(design, c2, l2);
    REQUIRE(l2.size() == 2);
    CHECK(l2.names() == (QStringList{QStringLiteral("A"), QStringLiteral("B")}));
    CHECK(l2.byName(QStringLiteral("B"))->priority == 2);
    CHECK(c2.resolveNet(QStringLiteral("GND")).className == QLatin1String("Power"));
    CHECK(l2.resolve(QStringLiteral("Clearance"), anyPad()).ruleName == QLatin1String("GAP_A"));

    // The S6 overload still reads the same object, and gets the same rules.
    pcb::NetClassSet c3;
    pcb::DesignRuleSet r3;
    pcb::pcbDesignFromJson(design, c3, r3);
    CHECK(r3.size() == 2);
    CHECK(r3.byName(QStringLiteral("GAP_B")) != nullptr);

    // A .vkd written by S6 (flat rules, no ruleSets) is lifted into ONE applied
    // set named "board" — no rule is lost, no rule moves.
    pcb::DesignRuleSet legacyRules;
    legacyRules.rules.push_back(clearanceRule(QStringLiteral("GAP_OLD"), 1,
                                              QStringLiteral("5mil")));
    const QJsonObject legacy = pcb::pcbDesignToJson(classes, legacyRules);
    CHECK(legacy.value(QStringLiteral("ruleSets")).isUndefined());
    pcb::RuleLibrary lifted;
    pcb::pcbDesignFromJson(legacy, c3, lifted);
    REQUIRE(lifted.size() == 1);
    CHECK(lifted.sets.front().name == QLatin1String("board"));
    CHECK(lifted.sets.front().applied);
    CHECK(lifted.ruleCount() == 1);
    CHECK(lifted.resolve(QStringLiteral("Clearance"), anyPad()).ruleName
          == QLatin1String("GAP_OLD"));

    // And the whole thing survives a real .vkd save/load.
    Document doc;
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib));
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("rules.vkd"));
    QString error;
    REQUIRE(NativeStore::save(doc, path, error));
    const std::unique_ptr<Document> back = NativeStore::load(path, error);
    REQUIRE(back);
    REQUIRE(back->hasPcbDesign());
    pcb::NetClassSet c4;
    pcb::RuleLibrary l4;
    pcb::pcbDesignFromJson(back->pcbDesign(), c4, l4);
    REQUIRE(l4.size() == 2);
    CHECK(l4.rulesHash(QStringLiteral("A")) == lib.rulesHash(QStringLiteral("A")));
}

TEST_CASE("PCB rule sets: the two S5M0 boards file their rules under 'altium-import'",
          "[pcb][ruleset]")
{
    for (const char* board : {"S5M0PCBA1", "S5M0PCBB1"}) {
        if (!haveBoard(board)) {
            SKIP(std::string("reference board not linked: ") + board);
        }
        const PcbDocImportResult imp = importPcbDoc(pcbRef(board));
        REQUIRE(imp.ok);

        // The 37/38 real rules landed in ONE named, applied set — they are not
        // left as an anonymous pile.
        REQUIRE(imp.ruleLibrary.size() == 1);
        const pcb::RuleSet* set = imp.ruleLibrary.byName(QString::fromLatin1(
            pcb::kAltiumImportSetName));
        REQUIRE(set);
        CHECK(set->applied);
        CHECK(set->priority == 1);
        CHECK(set->rules.size() == imp.ruleSet.size());
        CHECK(set->rules.size() == imp.stats.rules);
        CHECK(imp.ruleLibrary.rulesHash(QString::fromLatin1(pcb::kAltiumImportSetName)).size() == 64);

        // The .vkd attached to the import carries the sets AND the flat array an
        // S6 build reads, with the same number of rules.
        const QJsonObject design = imp.document->pcbDesign();
        CHECK(design.value(QStringLiteral("version")).toInt() == 2);
        CHECK(design.value(QStringLiteral("ruleSets")).toArray().size() == 1);
        CHECK(design.value(QStringLiteral("rules")).toArray().size() == imp.stats.rules);

        // Resolution through the library names the set, and gives the same rule
        // the flat model gave (S6 untouched).
        pcb::ScopeSubject pad;
        pad.isPad = true;
        pad.net = QStringLiteral("GND");
        const pcb::RuleResolution libRes =
            imp.ruleLibrary.resolve(QStringLiteral("Clearance"), pad);
        const pcb::RuleResolution flatRes = imp.ruleSet.resolve(QStringLiteral("Clearance"), pad);
        CHECK(libRes.ruleName == flatRes.ruleName);
        CHECK(libRes.priority == flatRes.priority);
        CHECK(libRes.ruleSet == QLatin1String("altium-import"));
        CHECK(libRes.setPriority == 1);
        CHECK_FALSE(libRes.setDecided); // one set: precedence never had to speak

        // The DRC through the library is still clean, and names both the rule
        // and the set it resolved in.
        const pcb::DrcReport rep = pcb::runDrc(*imp.document, imp.classSet, imp.ruleLibrary);
        CHECK(rep.widthViolations == 0);
        CHECK(rep.clearanceViolations == 0);
        CHECK(rep.violations.empty());
        CHECK(rep.widthRule == QLatin1String("Width"));
        CHECK(rep.widthRuleSet == QLatin1String("altium-import"));
        CHECK(rep.clearanceRule == QLatin1String("Clearance"));
        CHECK(rep.clearanceRuleSet == QLatin1String("altium-import"));
        CHECK(rep.minClearance == Catch::Approx(0.1016).margin(2.6e-5));
    }
}

TEST_CASE("PCB rule sets: a set exported from one board imports into another with the same hash",
          "[pcb][ruleset]")
{
    // Proof across two DISTINCT documents: export the rule set of board A, read
    // it into board B's model under a new name, and compare the sha256 of the
    // rules — identical before and after the trip.
    if (!haveBoard("S5M0PCBA1") || !haveBoard("S5M0PCBB1")) {
        SKIP("both reference boards must be linked");
    }
    const PcbDocImportResult a = importPcbDoc(pcbRef("S5M0PCBA1"));
    const PcbDocImportResult b = importPcbDoc(pcbRef("S5M0PCBB1"));
    REQUIRE(a.ok);
    REQUIRE(b.ok);

    const QString fromA = QString::fromLatin1(pcb::kAltiumImportSetName);
    const QString hashA = a.ruleLibrary.rulesHash(fromA);
    REQUIRE(hashA.size() == 64);
    // The two boards declare different rule counts, so their hashes must differ
    // — otherwise this proof would be measuring nothing.
    CHECK(a.ruleLibrary.rulesHash(fromA) != b.ruleLibrary.rulesHash(fromA));

    const QByteArray text = pcb::ruleSetExportText(*a.ruleLibrary.byName(fromA));
    pcb::RuleSet imported;
    QString error;
    REQUIRE(pcb::ruleSetImportText(text, imported, &error));
    imported.name = QStringLiteral("from-PCBA1"); // board B already has its own set

    pcb::RuleLibrary bLib = b.ruleLibrary;
    REQUIRE(bLib.add(imported, &error));
    CHECK(bLib.rulesHash(QStringLiteral("from-PCBA1")) == hashA);
    CHECK(bLib.byName(QStringLiteral("from-PCBA1"))->rules.size()
          == a.ruleLibrary.byName(fromA)->rules.size());

    // A re-export of the imported copy is byte-identical to what came in, modulo
    // the name the caller gave it.
    CHECK(pcb::ruleSetExportText(*bLib.byName(QStringLiteral("from-PCBA1")))
          != text); // the name differs...
    imported.name = fromA;
    CHECK(pcb::ruleSetExportText(imported) == text); // ...and with the same name, nothing else does
}
