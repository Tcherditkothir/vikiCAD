#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>

#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "pcb/Constraints.h"
#include "pcb/EffectiveRules.h"
#include "pcb/RuleEdit.h"

// E4 — the Board Setup panel and the rules inspector, proved at the level both
// of them stand on: the kernel.
//
// Every claim here is built so that it can FAIL:
//   * EDIT + ONE UNDO: a rule value edited inside a transaction moves the design
//     digest, and ONE undo brings back the exact digest the document had — and
//     the same holds for a set priority and a class membership, which are the
//     three gestures the panel offers;
//   * NO INVENTION: a parameter the rule does not carry is refused with the
//     parameters that exist, a value typed with a unit stays a length, a
//     priority below 1 is refused, a duplicate member is refused;
//   * THE INSPECTOR DOES NOT DECIDE: its rows carry the winner that
//     RuleLibrary::resolve (M5a) and resolveConstraint (M5c) named, and its
//     Match rows are exactly that resolution's candidates;
//   * A CONFLICT stays a conflict: both origins, and the winner named or nobody;
//   * THE PANEL AND THE COMMAND LINE SEE THE SAME SUBJECT: `PCBRULE INSPECT`
//     leaves the subject in the CommandContext the panel reads, and its winner
//     is the rule `PCBRULES NET` names.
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

pcb::DesignRule widthRule(const QString& name, const QString& minLimit, int priority = 1,
                          bool enabled = true,
                          const QString& scope1 = QStringLiteral("All"),
                          const QString& scope2 = QStringLiteral("All"))
{
    pcb::DesignRule r;
    r.kind = QStringLiteral("Width");
    r.name = name;
    r.enabled = enabled;
    r.priority = priority;
    r.netScope = QStringLiteral("AnyNet");
    r.scope1 = scope1;
    r.scope2 = scope2;
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("MINLIMIT"), minLimit));
    return r;
}

pcb::RuleLibrary libraryOf(const std::vector<pcb::DesignRule>& rules,
                           const QString& name = QStringLiteral("board-test"), int priority = 1)
{
    pcb::RuleLibrary lib;
    pcb::RuleSet s;
    s.name = name;
    s.priority = priority;
    s.applied = true;
    s.source = QStringLiteral("test");
    for (const pcb::DesignRule& r : rules)
        s.rules.rules.push_back(r);
    lib.add(s);
    return lib;
}

pcb::NetClassSet classesOf(const QString& className, const QStringList& members)
{
    pcb::NetClassSet classes;
    pcb::NetClass c;
    c.name = className;
    c.code = 0;
    c.kind = pcb::ClassKind::Net;
    c.members = members;
    classes.classes.push_back(c);
    return classes;
}

pcb::ScopeSubject netSubject(const QString& net, const QString& netClass = QString())
{
    pcb::ScopeSubject s;
    s.net = net;
    s.netClass = netClass;
    s.isTrack = true;
    return s;
}

EntityId addDirective(Document& doc, const QString& kind, const QString& targetKind,
                       const QString& target, double mm)
{
    auto t = std::make_unique<TextEntity>(Vec2d{0.0, 0.0}, 2.0, 0.0,
                                          QStringLiteral("%1 %2 %3")
                                              .arg(kind.toUpper(), targetKind.toUpper(), target));
    t->setExtraValue(QLatin1String(pcb::kConstraintTag), kind);
    t->setExtraValue(QLatin1String(pcb::kConstraintTargetTag), targetKind);
    t->setExtraValue(QLatin1String(pcb::kConstraintNameTag), target);
    t->setExtraValue(QLatin1String(pcb::kConstraintMmTag), mm);
    return doc.addEntity(std::move(t));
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

// The design digest as the document sees it right now.
QString docDesignHash(const Document& doc) { return pcb::designHash(doc.pcbDesign()); }

// Re-reads the model from the document, applies `edit`, writes it back — the
// path every gesture of the panel takes.
template <typename Edit>
bool editModel(Document& doc, Edit edit)
{
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
    if (!edit(classes, lib, matrix))
        return false;
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));
    return true;
}

} // namespace

TEST_CASE("E4: editing the design model is ONE undo, and it restores the exact digest",
          "[pcb][rules-ui]")
{
    const pcb::NetClassSet classes = classesOf(QStringLiteral("Power"), {QStringLiteral("+3V3")});
    const pcb::RuleLibrary lib =
        libraryOf({widthRule(QStringLiteral("Width"), QStringLiteral("0.10mm")),
                   widthRule(QStringLiteral("Width 2"), QStringLiteral("0.20mm"), 2)});
    pcb::ClearanceMatrix matrix;
    matrix.set(pcb::ClearanceObject::Pad, pcb::ClearanceObject::Track, 0.15);

    Document doc;
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix)); // outside a transaction: direct
    const QString initial = docDesignHash(doc);
    REQUIRE_FALSE(initial.isEmpty());

    // A write outside a transaction is NOT a journal step (import / load paths).
    CHECK_FALSE(doc.canUndo());

    // --- a rule value
    {
        OpenTx tx(doc);
        QString error;
        REQUIRE(editModel(doc,
                          [&](pcb::NetClassSet&, pcb::RuleLibrary& l, pcb::ClearanceMatrix&) {
                              return pcb::setRuleParam(l, QStringLiteral("board-test"),
                                                       QStringLiteral("Width"),
                                                       QStringLiteral("MINLIMIT"),
                                                       QStringLiteral("0.35mm"), &error);
                          }));
        CHECK(error.isEmpty());
    }
    const QString edited = docDesignHash(doc);
    CHECK(edited != initial);

    CHECK(doc.undo() == QLatin1String("test"));
    CHECK(docDesignHash(doc) == initial); // the exact blob, not an approximation

    CHECK(doc.redo() == QLatin1String("test"));
    CHECK(docDesignHash(doc) == edited);
    CHECK(doc.undo() == QLatin1String("test"));
    REQUIRE(docDesignHash(doc) == initial);

    // --- a set priority, same contract
    {
        OpenTx tx(doc);
        QString error;
        REQUIRE(editModel(doc,
                          [&](pcb::NetClassSet&, pcb::RuleLibrary& l, pcb::ClearanceMatrix&) {
                              return pcb::setSetPriority(l, QStringLiteral("board-test"), 4, &error);
                          }));
    }
    CHECK(docDesignHash(doc) != initial);
    CHECK(doc.undo() == QLatin1String("test"));
    CHECK(docDesignHash(doc) == initial);

    // --- a class membership, same contract
    {
        OpenTx tx(doc);
        QString error;
        REQUIRE(editModel(doc,
                          [&](pcb::NetClassSet& c, pcb::RuleLibrary&, pcb::ClearanceMatrix&) {
                              return pcb::addClassMember(c, QStringLiteral("Power"),
                                                         QStringLiteral("+5V"), &error);
                          }));
    }
    CHECK(docDesignHash(doc) != initial);
    CHECK(doc.undo() == QLatin1String("test"));
    CHECK(docDesignHash(doc) == initial);

    // And a write that changes nothing is not a journal step at all.
    {
        OpenTx tx(doc);
        doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));
    }
    CHECK(doc.stateId() == 0);
}

TEST_CASE("E4: the edit gestures refuse what the model does not state", "[pcb][rules-ui]")
{
    const pcb::RuleLibrary lib =
        libraryOf({widthRule(QStringLiteral("Width"), QStringLiteral("0.10mm"))});
    const pcb::NetClassSet classes =
        classesOf(QStringLiteral("Power"), {QStringLiteral("+3V3")});

    SECTION("an unknown parameter is refused and the error names the ones that exist")
    {
        pcb::RuleLibrary l = lib;
        QString error;
        CHECK_FALSE(pcb::setRuleParam(l, QStringLiteral("board-test"), QStringLiteral("Width"),
                                      QStringLiteral("GAP"), QStringLiteral("0.2mm"), &error));
        CHECK(error.contains(QLatin1String("MINLIMIT")));
        CHECK(error.contains(QLatin1String("GAP")));
        // Nothing moved.
        CHECK(l.byName(QStringLiteral("board-test"))->rules.byName(QStringLiteral("Width"))
                  ->raw(QStringLiteral("MINLIMIT"))
              == QLatin1String("0.10mm"));
    }

    SECTION("a value written with a unit stays a length, with millimetres computed")
    {
        pcb::RuleLibrary l = lib;
        QString error;
        QString before;
        REQUIRE(pcb::setRuleParam(l, QStringLiteral("board-test"), QStringLiteral("Width"),
                                  QStringLiteral("MINLIMIT"), QStringLiteral("12mil"), &error,
                                  &before));
        CHECK(before == QLatin1String("0.10mm"));
        const pcb::DesignRule* r =
            l.byName(QStringLiteral("board-test"))->rules.byName(QStringLiteral("Width"));
        REQUIRE(r);
        CHECK(r->raw(QStringLiteral("MINLIMIT")) == QLatin1String("12mil"));
        CHECK(r->mm(QStringLiteral("MINLIMIT")) == Catch::Approx(0.3048).margin(1e-6));
    }

    SECTION("an empty value, an unknown set and an unknown rule are refused")
    {
        pcb::RuleLibrary l = lib;
        QString error;
        CHECK_FALSE(pcb::setRuleParam(l, QStringLiteral("board-test"), QStringLiteral("Width"),
                                      QStringLiteral("MINLIMIT"), QStringLiteral("  "), &error));
        CHECK(error.contains(QLatin1String("empty")));
        CHECK_FALSE(pcb::setRuleParam(l, QStringLiteral("nope"), QStringLiteral("Width"),
                                      QStringLiteral("MINLIMIT"), QStringLiteral("1mm"), &error));
        CHECK(error.contains(QLatin1String("no rule set named")));
        CHECK_FALSE(pcb::setRuleParam(l, QStringLiteral("board-test"), QStringLiteral("nope"),
                                      QStringLiteral("MINLIMIT"), QStringLiteral("1mm"), &error));
        CHECK(error.contains(QLatin1String("no rule named")));
    }

    SECTION("a priority below 1 is refused, a rule can be switched off without losing it")
    {
        pcb::RuleLibrary l = lib;
        QString error;
        CHECK_FALSE(pcb::setSetPriority(l, QStringLiteral("board-test"), 0, &error));
        CHECK(error.contains(QLatin1String(">= 1")));
        REQUIRE(pcb::setRuleEnabled(l, QStringLiteral("board-test"), QStringLiteral("Width"),
                                    false, &error));
        const pcb::DesignRule* r =
            l.byName(QStringLiteral("board-test"))->rules.byName(QStringLiteral("Width"));
        REQUIRE(r);
        CHECK_FALSE(r->enabled);
        // Switching it off makes the resolution answer "no rule", not a zero.
        CHECK_FALSE(l.resolve(QStringLiteral("Width"), netSubject(QStringLiteral("+3V3"))).found);
    }

    SECTION("class membership: no duplicate, no removal of a non-member")
    {
        pcb::NetClassSet c = classes;
        QString error;
        CHECK(pcb::addClassMember(c, QStringLiteral("Power"), QStringLiteral("+5V"), &error));
        CHECK(c.byName(QStringLiteral("Power"))->members.size() == 2);
        CHECK_FALSE(pcb::addClassMember(c, QStringLiteral("Power"), QStringLiteral("+5V"), &error));
        CHECK(error.contains(QLatin1String("already a member")));
        CHECK(pcb::removeClassMember(c, QStringLiteral("Power"), QStringLiteral("+3V3"), &error));
        CHECK(c.byName(QStringLiteral("Power"))->members == QStringList{QStringLiteral("+5V")});
        CHECK_FALSE(
            pcb::removeClassMember(c, QStringLiteral("Power"), QStringLiteral("+3V3"), &error));
        CHECK(error.contains(QLatin1String("not a member")));
        CHECK_FALSE(pcb::addClassMember(c, QStringLiteral("nope"), QStringLiteral("+5V"), &error));
        CHECK(error.contains(QLatin1String("no class named")));
    }
}

TEST_CASE("E4: the inspector lists exactly what the resolution decided, with origins",
          "[pcb][rules-ui]")
{
    const pcb::RuleLibrary lib = libraryOf(
        {widthRule(QStringLiteral("W1"), QStringLiteral("0.10mm"), 1),
         widthRule(QStringLiteral("W2"), QStringLiteral("0.20mm"), 2),
         widthRule(QStringLiteral("W3"), QStringLiteral("0.30mm"), 3, /*enabled=*/false),
         widthRule(QStringLiteral("W4"), QStringLiteral("0.40mm"), 4, true,
                   QStringLiteral("IsBGA"), QStringLiteral("All")),
         widthRule(QStringLiteral("W5"), QStringLiteral("0.50mm"), 5, true,
                   QStringLiteral("InNet('OTHER')"), QStringLiteral("All"))});
    const pcb::NetClassSet classes;
    const pcb::SchConstraintSet sch; // no directive: the board answers alone
    const pcb::ScopeSubject a = netSubject(QStringLiteral("+3V3"));

    // The verdicts and the resolution are the SAME evaluation: Match rows are
    // resolve()'s candidates, in the same order. A drift fails here.
    const pcb::DesignRuleSet& set = lib.sets.front().rules;
    QStringList matches;
    int disabled = 0;
    int unsupported = 0;
    int noMatch = 0;
    for (const pcb::RuleVerdictRow& v : set.verdicts(QStringLiteral("Width"), a)) {
        switch (v.verdict) {
        case pcb::RuleVerdict::Match:
            matches.append(v.rule->name);
            break;
        case pcb::RuleVerdict::Disabled:
            ++disabled;
            break;
        case pcb::RuleVerdict::Unsupported:
            ++unsupported;
            CHECK(v.unsupported.contains(QLatin1String("IsBGA")));
            break;
        case pcb::RuleVerdict::NoMatch:
            ++noMatch;
            break;
        case pcb::RuleVerdict::OtherKind:
            break;
        }
    }
    // `verdicts` pins to the SET's own resolution (every matching rule, best
    // first). The library's resolve() lists only the rules tied at the best
    // priority — the winner of phase 2 — so it is checked separately.
    const QStringList setCandidates = set.resolve(QStringLiteral("Width"), a).candidates;
    CHECK(matches == setCandidates);
    const pcb::RuleResolution res = lib.resolve(QStringLiteral("Width"), a);
    CHECK(res.ruleName == QLatin1String("W1"));
    CHECK(res.candidates == QStringList{QStringLiteral("W1")});
    CHECK(matches == (QStringList{QStringLiteral("W1"), QStringLiteral("W2")}));
    CHECK(disabled == 1);
    CHECK(unsupported == 1);
    CHECK(noMatch == 1);

    // The rows: two in force, the winner named by the library, the skipped rules
    // PRESENT and named as skipped (never silently dropped).
    const std::vector<pcb::EffectiveRuleRow> rows =
        pcb::effectiveRuleRows(classes, lib, sch, QStringLiteral("Width"), a);
    REQUIRE(rows.size() == 5);
    int eligible = 0;
    int winners = 0;
    for (const pcb::EffectiveRuleRow& r : rows) {
        if (r.eligible)
            ++eligible;
        if (r.winner) {
            ++winners;
            CHECK(r.name == QLatin1String("W1"));
            CHECK(r.set == QLatin1String("board-test"));
            CHECK(r.origin == pcb::RuleOrigin::PcbRule);
            CHECK(r.value == QLatin1String("0.1000 mm"));
            CHECK(r.originText.contains(QLatin1String("in set 'board-test'")));
        }
        if (r.name == QLatin1String("W3")) {
            CHECK_FALSE(r.eligible);
            CHECK(r.note.contains(QLatin1String("disabled")));
        }
        if (r.name == QLatin1String("W4")) {
            CHECK_FALSE(r.eligible);
            CHECK(r.note.contains(QLatin1String("scope not evaluated")));
        }
    }
    CHECK(eligible == 2);
    CHECK(winners == 1);
    // Resolution order: priority 1 before priority 2.
    CHECK(rows.front().name == QLatin1String("W1"));
    CHECK(rows.at(1).name == QLatin1String("W2"));

    // One sentence per kind, the one the panel shows in bold.
    const QString summary = pcb::effectiveRowSummary(rows, QStringLiteral("Width"));
    CHECK(summary.contains(QLatin1String("rule 'W1' of set 'board-test' wins")));
    CHECK(summary.contains(QLatin1String("0.1000 mm")));

    // A rule that applies THROUGH a net class says so: that is the third origin.
    const pcb::RuleLibrary classLib = libraryOf({widthRule(
        QStringLiteral("Wclass"), QStringLiteral("0.25mm"), 1,
        true, QStringLiteral("InNetClass('Power')"), QStringLiteral("All"))});
    const pcb::NetClassSet classSet = classesOf(QStringLiteral("Power"),
                                                {QStringLiteral("+3V3")});
    const pcb::ScopeSubject withClass = netSubject(QStringLiteral("+3V3"),
                                                   QStringLiteral("Power"));
    const std::vector<pcb::EffectiveRuleRow> classRows =
        pcb::effectiveRuleRows(classSet, classLib, sch, QStringLiteral("Width"), withClass);
    REQUIRE(classRows.size() == 1);
    CHECK(classRows.front().origin == pcb::RuleOrigin::NetClass);
    CHECK(classRows.front().originText.contains(QLatin1String("through net class 'Power'")));
}

TEST_CASE("E4: a schematic directive outranks the board rule and the inspector names the winner",
          "[pcb][rules-ui]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addDirective(doc, QStringLiteral("width"), QStringLiteral("net"), QStringLiteral("+3V3"), 0.30);
    }
    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(doc);
    REQUIRE(sch.size() == 1);

    const pcb::NetClassSet classes =
        classesOf(QStringLiteral("Power"), {QStringLiteral("+3V3")});
    const pcb::RuleLibrary lib =
        libraryOf({widthRule(QStringLiteral("Width"), QStringLiteral("0.10mm"))});
    const pcb::ScopeSubject a = netSubject(QStringLiteral("+3V3"), QStringLiteral("Power"));

    const std::vector<pcb::EffectiveRuleRow> rows =
        pcb::effectiveRuleRows(classes, lib, sch, QStringLiteral("Width"), a);
    REQUIRE(rows.size() == 2);

    // Rank 3 (one net) outranks rank 0 (board-wide): the directive wins, and the
    // disagreement is a CONFLICT carrying both values and both origins.
    const pcb::EffectiveRuleRow& win = rows.front();
    CHECK(win.origin == pcb::RuleOrigin::Schematic);
    CHECK(win.rank == 3);
    CHECK(win.winner);
    CHECK(win.conflict);
    CHECK(win.value == QLatin1String("0.3000 mm"));
    CHECK(win.note.contains(QLatin1String("more specific")));
    const pcb::EffectiveRuleRow& loser = rows.back();
    CHECK(loser.origin == pcb::RuleOrigin::PcbRule);
    CHECK_FALSE(loser.winner);
    CHECK(loser.conflict);
    CHECK(loser.value == QLatin1String("0.1000 mm"));

    const QString summary = pcb::effectiveRowSummary(rows, QStringLiteral("Width"));
    CHECK(summary.contains(QLatin1String("schematic directive")));
    CHECK(summary.contains(QLatin1String("wins")));
    CHECK(summary.contains(QLatin1String("conflict")));

    // And the kernel's own arbitration says the same thing — the inspector is not
    // a second opinion.
    // resolveConstraint speaks the constraint vocabulary ("width"), like
    // PCBCONSTRAINT and the DRC do; the inspector translates the rule kind once
    // (pcb/EffectiveRules.cpp) and this check pins the kernel's own answer.
    const pcb::EffectiveConstraint ec =
        pcb::resolveConstraint(sch, lib, classes, QStringLiteral("width"), a);
    CHECK(ec.conflict);
    CHECK(ec.winner == QLatin1String("schema"));
    CHECK(ec.mm == Catch::Approx(0.30).margin(1e-9));
    CHECK(ec.otherMm == Catch::Approx(0.10).margin(1e-9));
}

TEST_CASE("E4: PCBRULE / PCBCLASS edit the model through the processor, and UNDO takes it back",
          "[pcb][rules-ui]")
{
    Rig rig;
    const pcb::NetClassSet classes =
        classesOf(QStringLiteral("Power"), {QStringLiteral("+3V3")});
    const pcb::RuleLibrary lib =
        libraryOf({widthRule(QStringLiteral("Width"), QStringLiteral("0.10mm"))});
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib));
    const QString initial = docDesignHash(rig.doc);

    // --- a rule value, quoted name and all
    REQUIRE(rig.run(QStringLiteral("PCBRULE SET \"board-test\" \"Width\" MINLIMIT 0.35mm")));
    // QStringLiteral, not QLatin1String: the arrow is UTF-8 and QLatin1String
    // would compare three Latin-1 chars to it (docs/LESSONS.md).
    CHECK(rig.log().contains(QStringLiteral("'Width' MINLIMIT = '0.10mm' → '0.35mm' (0.3500 mm)")));
    CHECK(rig.log().contains(QLatin1String("one UNDO")));
    // The value is in the DOCUMENT, not only in the log.
    {
        pcb::NetClassSet c;
        pcb::RuleLibrary l;
        pcb::pcbDesignFromJson(rig.doc.pcbDesign(), c, l);
        const pcb::DesignRule* r =
            l.byName(QStringLiteral("board-test"))->rules.byName(QStringLiteral("Width"));
        REQUIRE(r);
        CHECK(r->mm(QStringLiteral("MINLIMIT")) == Catch::Approx(0.35).margin(1e-9));
    }
    CHECK(docDesignHash(rig.doc) != initial);

    // One undo, and the document is exactly what it was — digest included.
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("UNDO")));
    CHECK(rig.log().contains(QLatin1String("undid PCBRULE SET")));
    CHECK(docDesignHash(rig.doc) == initial);

    // --- a class membership through the same path
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLASS ADD Power +5V")));
    CHECK(rig.log().contains(QLatin1String("now 2 member(s)")));
    CHECK(docDesignHash(rig.doc) != initial);
    REQUIRE(rig.run(QStringLiteral("UNDO")));
    CHECK(docDesignHash(rig.doc) == initial);
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLASS REMOVE Power +3V3")));
    CHECK(rig.log().contains(QLatin1String("now 0 member(s)")));
    REQUIRE(rig.run(QStringLiteral("UNDO")));
    CHECK(docDesignHash(rig.doc) == initial);

    // --- a set priority through the existing verb is journaled too
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("RULESET APPLY board-test PRIORITY 3")));
    CHECK(docDesignHash(rig.doc) != initial);
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("UNDO")));
    CHECK(docDesignHash(rig.doc) == initial);

    // --- the clearance matrix gesture as well (in-place editing of the grid)
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCLEARANCE SET pad/track 0.20")));
    CHECK(docDesignHash(rig.doc) != initial);
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("UNDO")));
    CHECK(docDesignHash(rig.doc) == initial);

    // --- a refused edit does not open a journal step
    // A refused edit changes nothing and opens no journal step. `submit` reports
    // ok for a command that ran and said why it did nothing (the "ok is not an
    // effect" rule): the DOCUMENT and the UNDO stack are what prove the refusal.
    rig.clear();
    rig.run(QStringLiteral("PCBRULE SET board-test Width NOSUCH 1mm"));
    CHECK(rig.log().contains(QLatin1String("carries no parameter")));
    CHECK(docDesignHash(rig.doc) == initial);
}

TEST_CASE("E4: PCBRULE INSPECT answers the same question as PCBRULES NET, and feeds the panel",
          "[pcb][rules-ui]")
{
    Rig rig;
    const pcb::NetClassSet classes =
        classesOf(QStringLiteral("Power"), {QStringLiteral("+3V3")});
    const pcb::RuleLibrary lib =
        libraryOf({widthRule(QStringLiteral("Width"), QStringLiteral("0.10mm")),
                   widthRule(QStringLiteral("Width 2"), QStringLiteral("0.20mm"), 2)},
                  QStringLiteral("board"), 1);
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib));

    // The panel's state is the command's state: one subject, one answer.
    REQUIRE(rig.run(QStringLiteral("PCBRULE INSPECT NET +3V3")));
    CHECK(rig.ctx.ruleInspection().active);
    CHECK(rig.ctx.ruleInspection().net == QLatin1String("+3V3"));
    const QString inspectLog = rig.log();
    CHECK(inspectLog.contains(QLatin1String("Net '+3V3'")));
    CHECK(inspectLog.contains(QLatin1String("class: 'Power' (user net class)")));
    CHECK(inspectLog.contains(QLatin1String("WINNER")));
    CHECK(inspectLog.contains(QStringLiteral("→ Width: rule 'Width' of set 'board' wins")));

    // The command that has always answered this question names the same winner.
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBRULES NET +3V3")));
    const QString rulesLog = rig.log();
    CHECK(rulesLog.contains(QLatin1String("Width: rule 'Width' priority 1 of set 'board'")));

    // The subject survives as session state for the panel, and a second kind is
    // asked about for a pad (PolygonConnect), like PCBRULES does.
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBRULE INSPECT NET +3V3 LAYER 1")));
    CHECK(rig.ctx.ruleInspection().layer == 1);
    CHECK(rig.log().contains(QLatin1String("layer 1")));
}

TEST_CASE("E4: on S5M0PCBA1 the inspector names the rule PCBRULES names", "[pcb][rules-ui]")
{
    if (!haveBoard("S5M0PCBA1")) {
        SUCCEED("reference board absent: " + pcbRef("S5M0PCBA1").toStdString());
        return;
    }
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    // The counters the Board Setup panel shows must be these numbers — they are
    // what PCBRULES prints for the same board (37 rules, 15 classes).
    CHECK(imp.classSet.size() == 15);
    CHECK(imp.ruleLibrary.ruleCount() == 37);
    CHECK(imp.ruleLibrary.appliedCount() == 1);

    Rig rig;
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(imp.classSet, imp.ruleLibrary));

    // Pick the first net that the classes claim, so the subject is real.
    QString net;
    // The reference board files ONE net class, the built-in "All Nets" with no
    // member list: the net comes from the DRAWING (a pad's pcb.net tag), which is
    // also how the inspector resolves an object selected on the canvas.
    REQUIRE(imp.document);
    for (const EntityId id : imp.document->drawOrder()) {
        const Entity* e = imp.document->entity(id);
        if (!e)
            continue;
        const QString candidate = e->extra().value(QStringLiteral("pcb.net")).toString();
        if (!candidate.isEmpty()) {
            net = candidate;
            break;
        }
    }
    REQUIRE_FALSE(net.isEmpty());

    const pcb::NetClassResolution cr = imp.classSet.resolveNet(net);
    pcb::ScopeSubject a;
    a.net = net;
    a.netClass = cr.className;
    a.isTrack = true;
    const pcb::SchConstraintSet sch; // a bare .PcbDoc carries no schematic side
    const std::vector<pcb::EffectiveRuleRow> rows =
        pcb::effectiveRuleRows(imp.classSet, imp.ruleLibrary, sch, QStringLiteral("Width"), a);
    const pcb::RuleResolution res = imp.ruleLibrary.resolve(QStringLiteral("Width"), a);
    REQUIRE(res.found);

    bool marked = false;
    for (const pcb::EffectiveRuleRow& r : rows)
        if (r.winner) {
            marked = true;
            CHECK(r.name == res.ruleName);
            CHECK(r.set == res.ruleSet);
        }
    CHECK(marked);

    // And through the command line on the same document: the same winner.
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBRULE INSPECT NET \"%1\"").arg(net)));
    CHECK(rig.log().contains(QStringLiteral("rule '%1' of set '%2' wins")
                                 .arg(res.ruleName, res.ruleSet)));
}
