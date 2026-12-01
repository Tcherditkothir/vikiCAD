#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <QCryptographicHash>

#include <algorithm>
#include <chrono>
#include <cstdio>

#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "pcb/DesignRules.h"
#include "pcb/Drc.h"
#include "pcb/LayerTable.h"
#include "pcb/NetClass.h"
#include "pcb/PadStack.h"
#include "pcb/Polygon.h"

// S6 — net classes and design rules as first-class objects.
//
// The evidence is in three layers, kept apart on purpose:
//   * the MODEL (resolution, priority, tie, unsupported scope, JSON) is tested
//     on sets built here, so every rule of behaviour is isolated and named;
//   * the READER is tested on the two real S5M0 boards: 37 and 38 rules, 15
//     classes, the counts per RULEKIND, and — the only third-party judge
//     available for this file — Altium's OWN rule export (.RUL), which states
//     the same four minimums the parsed rules carry;
//   * the DRC is tested on those boards with a claim that can fail: no track
//     outside its Width rule and no pair of different nets below its Clearance
//     rule, at the values the file declares.
//
// The reference boards live outside the repository (Lex's project), reached
// through a stable link folder; every real-file case SKIPs when they are absent.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";
const char* kKitRef = "/home/lex/computer/pcb-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

// Altium's own design-rule export, shipped with the fab kit next to the gerbers.
QString rulRef(const char* kit, const char* board)
{
    return QString::fromLatin1(kKitRef) + QLatin1Char('/') + QLatin1String(kit) + QLatin1Char('/')
           + QLatin1String(board) + QStringLiteral(".RUL");
}

bool haveBoard(const char* board) { return QFileInfo::exists(pcbRef(board)); }

pcb::NetClass makeClass(const QString& name, int code, bool super, const QStringList& members = {})
{
    pcb::NetClass c;
    c.name = name;
    c.code = code;
    c.kind = pcb::classKindFromCode(code);
    c.superClass = super;
    c.members = members;
    return c;
}

pcb::DesignRule makeRule(const QString& kind, const QString& name, int priority,
                         const QString& scope1, const QString& scope2, bool enabled = true)
{
    pcb::DesignRule r;
    r.kind = kind;
    r.name = name;
    r.priority = priority;
    r.enabled = enabled;
    r.netScope = QStringLiteral("AnyNet");
    r.scope1 = scope1;
    r.scope2 = scope2;
    return r;
}

// "Minimum=4.00" of Altium's .RUL export, in mil, one line per rule.
double rulMinimumMil(const QString& path, const QString& kind)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return -1.0;
    const QStringList lines = QString::fromLatin1(f.readAll()).split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        if (!line.startsWith(QLatin1String("RuleKind=")))
            continue;
        const QStringList fields = line.split(QLatin1Char('|'));
        QString ruleKind, minimum;
        for (const QString& field : fields) {
            if (field.startsWith(QLatin1String("RuleKind=")))
                ruleKind = field.mid(9).trimmed();
            else if (field.startsWith(QLatin1String("Minimum=")))
                minimum = field.mid(8).trimmed();
        }
        if (ruleKind == kind)
            return minimum.toDouble();
    }
    return -1.0;
}

} // namespace

TEST_CASE("PCB design model: the class families and their codes are the file's", "[pcb][s6]")
{
    CHECK(pcb::classKindFromCode(0) == pcb::ClassKind::Net);
    CHECK(pcb::classKindFromCode(1) == pcb::ClassKind::Component);
    CHECK(pcb::classKindFromCode(3) == pcb::ClassKind::Pad);
    CHECK(pcb::classKindFromCode(4) == pcb::ClassKind::Layer);
    CHECK(pcb::classKindFromCode(6) == pcb::ClassKind::DifferentialPair);
    CHECK(pcb::classKindFromCode(7) == pcb::ClassKind::Polygon);
    // A code this model does not know is kept as Unknown with its number, not
    // folded into a family it might not belong to.
    CHECK(pcb::classKindFromCode(5) == pcb::ClassKind::Unknown);
    CHECK(pcb::classKindFromCode(42) == pcb::ClassKind::Unknown);
    CHECK(pcb::classKindName(pcb::classKindFromCode(42)) == QLatin1String("unknown"));
    CHECK(pcb::classKindName(pcb::ClassKind::DifferentialPair)
          == QLatin1String("differential-pair"));
}

TEST_CASE("PCB design model: a net resolves to ONE class, or the ambiguity is named", "[pcb][s6]")
{
    pcb::NetClassSet set;
    set.classes.push_back(makeClass(QStringLiteral("All Nets"), 0, true));
    set.classes.push_back(
        makeClass(QStringLiteral("Power"), 0, false, {QStringLiteral("GND"), QStringLiteral("+3V3")}));

    // No user class claims the net: the built-in catch-all, and the report says
    // it is the catch-all rather than pretending a user class matched.
    const pcb::NetClassResolution gnd = set.resolveNet(QStringLiteral("MCLR"));
    CHECK(gnd.className == QLatin1String("All Nets"));
    CHECK(gnd.viaSuperClass);
    CHECK_FALSE(gnd.ambiguous);
    CHECK(gnd.candidates.isEmpty());

    const pcb::NetClassResolution p3 = set.resolveNet(QStringLiteral("GND"));
    CHECK(p3.className == QLatin1String("Power"));
    CHECK_FALSE(p3.viaSuperClass);
    CHECK(p3.candidates == QStringList{QStringLiteral("Power")});

    // Two user classes claiming the same net is NOT resolved by taking the
    // first: the candidates are named and no class is returned.
    set.classes.push_back(
        makeClass(QStringLiteral("Analog"), 0, false, {QStringLiteral("GND")}));
    const pcb::NetClassResolution both = set.resolveNet(QStringLiteral("GND"));
    CHECK(both.ambiguous);
    CHECK(both.className.isEmpty());
    CHECK(both.candidates == (QStringList{QStringLiteral("Power"), QStringLiteral("Analog")}));

    // An empty net is not a member of anything, superclass included.
    const pcb::NetClassResolution none = set.resolveNet(QString());
    CHECK(none.className.isEmpty());
    CHECK_FALSE(none.viaSuperClass);

    CHECK(set.countOf(pcb::ClassKind::Net) == 3);
    CHECK(set.names(pcb::ClassKind::Component).isEmpty());
    CHECK(set.superClassName(pcb::ClassKind::Net) == QLatin1String("All Nets"));
}

TEST_CASE("PCB design model: only the scope subset the model really evaluates matches",
          "[pcb][s6]")
{
    pcb::ScopeSubject pad;
    pad.net = QStringLiteral("GND");
    pad.netClass = QStringLiteral("Power");
    pad.component = QStringLiteral("C7");
    pad.componentClass = QStringLiteral("S5M0PCBA1");
    pad.isPad = true;
    pad.layer = 1;

    const auto match = [&](const char* expr) { return pcb::evaluateScope(QString::fromLatin1(expr), pad); };
    const auto against = [&](const char* expr) {
        pcb::ScopeSubject via;
        via.net = QStringLiteral("+3V3");
        via.netClass = QStringLiteral("Power");
        via.isVia = true;
        return pcb::evaluateScope(QString::fromLatin1(expr), via);
    };

    CHECK(match("All").supported);
    CHECK(match("All").match);
    // A bare predicate is supported and answers about the OBJECT KIND.
    CHECK(match("IsPad").match);
    CHECK_FALSE(match("IsVia").match);
    CHECK(against("IsVia").match);
    CHECK_FALSE(against("IsPad").match);
    // Membership functions, one and several arguments.
    CHECK(match("InNet('GND')").match);
    CHECK_FALSE(match("InNet('+5V')").match);
    CHECK(match("InNet('+5V','GND')").match);
    CHECK(match("InNetClass('Power')").match);
    CHECK_FALSE(match("InNetClass('Analog')").match);
    CHECK(match("InComponent('C7')").match);
    CHECK(match("InComponentClass('S5M0PCBA1')").match);
    // An empty subject matches only "All": a rule scoped to a net is NOT a
    // candidate for a question that names no net.
    CHECK(pcb::evaluateScope(QStringLiteral("All"), pcb::ScopeSubject{}).match);
    CHECK_FALSE(pcb::evaluateScope(QStringLiteral("InNet('GND')"), pcb::ScopeSubject{}).match);

    // Everything else is UNSUPPORTED — and says which function it refused.
    for (const char* expr : {"IsBGA", "IsSOIC", "IsLCC", "(CompPinCount < 5)", "OnLayer('Top Layer')"}) {
        const pcb::ScopeMatch m = match(expr);
        CHECK_FALSE(m.supported);
        CHECK_FALSE(m.match);
        CHECK_FALSE(m.function.isEmpty());
    }
    CHECK(match("IsBGA").function == QLatin1String("IsBGA"));
    CHECK(match("(CompPinCount < 5)").function == QLatin1String("(CompPinCount < 5)"));
}

TEST_CASE("PCB design model: a parameter is a length only when the file says so", "[pcb][s6]")
{
    pcb::DesignRule r;
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"), QStringLiteral("4mil")));
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("WIDTH"), QStringLiteral("0.5mm")));
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("SPAN"), QStringLiteral("1in")));
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("FAVIMP"), QStringLiteral("50.000000")));
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("RELIEFENTRIES"), QStringLiteral("4")));
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("ENFORCE"), QStringLiteral("TRUE")));

    CHECK(r.mm(QStringLiteral("GAP")) == Catch::Approx(0.1016).epsilon(1e-9));
    CHECK(r.mm(QStringLiteral("WIDTH")) == Catch::Approx(0.5).epsilon(1e-9));
    CHECK(r.mm(QStringLiteral("SPAN")) == Catch::Approx(25.4).epsilon(1e-9));
    // A bare number is NOT millimetres: it is a ratio, a count or an enum, and
    // the model must not invent a length out of it.
    CHECK_FALSE(r.param(QStringLiteral("FAVIMP"))->isLength);
    CHECK(r.mm(QStringLiteral("FAVIMP"), -1.0) == -1.0);
    CHECK(r.integer(QStringLiteral("RELIEFENTRIES")) == 4);
    CHECK(r.flag(QStringLiteral("ENFORCE")));
    CHECK_FALSE(r.flag(QStringLiteral("ABSENT"), false));
    CHECK(r.raw(QStringLiteral("FAVIMP")) == QLatin1String("50.000000"));
}

TEST_CASE("PCB design rules: priority decides, a tie is named, a gap is never averaged",
          "[pcb][s6]")
{
    pcb::DesignRuleSet set;
    // The shape of a real Altium fanout ladder: specific scopes at priority 1-4,
    // the catch-all at 5. Lower number = higher priority.
    set.rules.push_back(makeRule(QStringLiteral("FanoutControl"), QStringLiteral("Fanout_Default"), 5,
                                 QStringLiteral("All"), QStringLiteral("All")));
    set.rules.push_back(makeRule(QStringLiteral("FanoutControl"), QStringLiteral("Fanout_Small"), 4,
                                 QStringLiteral("(CompPinCount < 5)"), QStringLiteral("All")));
    set.rules.push_back(makeRule(QStringLiteral("FanoutControl"), QStringLiteral("Fanout_BGA"), 1,
                                 QStringLiteral("IsBGA"), QStringLiteral("All")));
    set.rules.push_back(makeRule(QStringLiteral("FanoutControl"), QStringLiteral("Fanout_Off"), 1,
                                 QStringLiteral("IsPad"), QStringLiteral("All"), false));

    // A pad subject: only "All" and "IsPad" are evaluable, and the IsPad rule is
    // disabled — so the catch-all wins, and the two unsupported scopes are
    // NAMED rather than silently made non-matching.
    pcb::ScopeSubject pad;
    pad.net = QStringLiteral("GND");
    pad.isPad = true;
    const pcb::RuleResolution r1 = set.resolve(QStringLiteral("FanoutControl"), pad);
    CHECK(r1.found);
    CHECK(r1.ruleName == QLatin1String("Fanout_Default"));
    CHECK(r1.priority == 5);
    CHECK_FALSE(r1.conflict);
    CHECK(r1.disabled == 1);
    CHECK(r1.excluded.size() == 2);
    CHECK(r1.excluded.at(0).contains(QLatin1String("Fanout_Small")));
    CHECK(r1.excluded.at(0).contains(QLatin1String("(CompPinCount < 5)")));
    CHECK(r1.excluded.at(1).contains(QLatin1String("Fanout_BGA")));
    CHECK(r1.candidates == (QStringList{QStringLiteral("Fanout_Default")}));

    // A tie at the winning priority is a CONFLICT: both names are reported and
    // no single rule is presented as the answer.
    set.rules.push_back(makeRule(QStringLiteral("FanoutControl"), QStringLiteral("Fanout_Rival"), 5,
                                 QStringLiteral("All"), QStringLiteral("All")));
    const pcb::RuleResolution tie = set.resolve(QStringLiteral("FanoutControl"), pad);
    CHECK(tie.found);
    CHECK(tie.conflict);
    CHECK(tie.priority == 5);
    CHECK(tie.tied == (QStringList{QStringLiteral("Fanout_Default"), QStringLiteral("Fanout_Rival")}));
    CHECK(tie.candidates.size() == 2);

    // A kind with no rule at all is "found == false", never a default rule.
    const pcb::RuleResolution none = set.resolve(QStringLiteral("Clearance"), pad);
    CHECK_FALSE(none.found);
    CHECK_FALSE(none.conflict);
    CHECK(none.candidates.isEmpty());

    // The second scope is only eligible for the second subject: a rule scoped to
    // a different net is not a candidate when that net is not named.
    pcb::DesignRuleSet nets;
    pcb::DesignRule r = makeRule(QStringLiteral("Clearance"), QStringLiteral("Clearance_GND"),
                                 1, QStringLiteral("InNet('GND')"), QStringLiteral("All"));
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"), QStringLiteral("8mil")));
    nets.rules.push_back(r);
    pcb::ScopeSubject gnd;
    gnd.net = QStringLiteral("GND");
    pcb::ScopeSubject sig;
    sig.net = QStringLiteral("SIG");
    CHECK(nets.resolve(QStringLiteral("Clearance"), gnd).ruleName == QLatin1String("Clearance_GND"));
    CHECK_FALSE(nets.resolve(QStringLiteral("Clearance"), sig).found);
}

TEST_CASE("PCB design model: classes and rules survive the .vkd as one object", "[pcb][s6]")
{
    pcb::NetClassSet classes;
    classes.classes.push_back(makeClass(QStringLiteral("All Nets"), 0, true));
    classes.classes.push_back(
        makeClass(QStringLiteral("Power"), 0, false, {QStringLiteral("GND")}));
    pcb::DesignRuleSet rules;
    pcb::DesignRule r = makeRule(QStringLiteral("Clearance"), QStringLiteral("Clearance"), 1,
                                 QStringLiteral("All"), QStringLiteral("All"));
    r.netScope = QStringLiteral("DifferentNets");
    r.recordTag = 0;
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"), QStringLiteral("4mil")));
    rules.rules.push_back(r);

    const QJsonObject design = pcb::pcbDesignToJson(classes, rules);
    pcb::NetClassSet back;
    pcb::DesignRuleSet backRules;
    pcb::pcbDesignFromJson(design, back, backRules);

    REQUIRE(back.size() == 2);
    CHECK(back.byName(QStringLiteral("Power"))->members == QStringList{QStringLiteral("GND")});
    CHECK(back.resolveNet(QStringLiteral("GND")).className == QLatin1String("Power"));
    REQUIRE(backRules.size() == 1);
    const pcb::DesignRule* cr = backRules.byName(QStringLiteral("Clearance"));
    REQUIRE(cr);
    CHECK(cr->netScope == QLatin1String("DifferentNets"));
    CHECK(cr->priority == 1);
    // The typing survives: the length is recomputed from the raw text, so a
    // reloaded rule measures the same millimetres.
    CHECK(cr->mm(QStringLiteral("GAP")) == Catch::Approx(0.1016).epsilon(1e-9));
}

TEST_CASE("PCB design model: the two S5M0 boards carry their rules and classes in the file",
          "[pcb][s6]")
{
    struct Expected {
        const char* board;
        int rules;
        int classes;
    };
    for (const Expected& e : {Expected{"S5M0PCBA1", 37, 15}, Expected{"S5M0PCBB1", 38, 15}}) {
        if (!haveBoard(e.board)) {
            SKIP(std::string("reference board not linked: ") + e.board);
        }
        const PcbDocImportResult imp = importPcbDoc(pcbRef(e.board));
        REQUIRE(imp.ok);
        // A framing error would show up here: reading Rules6 as a u32 length
        // ("0x0000014A E") yields ZERO rules and a warning, not a silent zero.
        for (const QString& w : imp.warnings)
            CHECK_FALSE(w.startsWith(QLatin1String("Rules6")));
        for (const QString& w : imp.warnings)
            CHECK_FALSE(w.startsWith(QLatin1String("Classes6")));

        CHECK(imp.stats.rules == e.rules);
        CHECK(imp.ruleSet.size() == e.rules);
        CHECK(imp.stats.classes == e.classes);
        CHECK(imp.classSet.size() == e.classes);

        // Every rule names its kind, and the kinds are the ones the boards use.
        for (const pcb::DesignRule& r : imp.ruleSet.rules)
            CHECK_FALSE(r.kind.isEmpty());
        CHECK(imp.ruleSet.kinds().size() == 32);
        CHECK(imp.ruleSet.countOf(QStringLiteral("Clearance")) == 1);
        CHECK(imp.ruleSet.countOf(QStringLiteral("Width")) == 1);
        CHECK(imp.ruleSet.countOf(QStringLiteral("FanoutControl")) == 5);
        CHECK(imp.ruleSet.countOf(QStringLiteral("PolygonConnect")) == 2);

        // Class families, straight from Classes6 KIND codes.
        CHECK(imp.classSet.countOf(pcb::ClassKind::Net) == 1);
        CHECK(imp.classSet.countOf(pcb::ClassKind::Component) == 6);
        CHECK(imp.classSet.countOf(pcb::ClassKind::Pad) == 1);
        CHECK(imp.classSet.countOf(pcb::ClassKind::Layer) == 4);
        CHECK(imp.classSet.countOf(pcb::ClassKind::FromTo) == 1);
        CHECK(imp.classSet.countOf(pcb::ClassKind::DifferentialPair) == 1);
        CHECK(imp.classSet.countOf(pcb::ClassKind::Polygon) == 1);
        CHECK(imp.classSet.superClassName(pcb::ClassKind::Net) == QLatin1String("All Nets"));
        int supers = 0, autos = 0;
        for (const pcb::NetClass& c : imp.classSet.classes) {
            supers += c.superClass ? 1 : 0;
            autos += c.autoGenerated ? 1 : 0;
        }
        CHECK(supers == 10);
        CHECK(autos == 4);

        // The design model rides on the document, so a saved .vkd keeps it.
        CHECK(imp.document->hasPcbDesign());
        CHECK(imp.document->pcbDesign().value(QStringLiteral("rules")).toArray().size() == e.rules);
        CHECK(imp.document->pcbDesign().value(QStringLiteral("classes")).toArray().size()
              == e.classes);
    }
}

TEST_CASE("PCB design model: the parsed minimums agree with Altium's own rule export",
          "[pcb][s6]")
{
    // .RUL is written by Altium from the very board we read: one line per rule,
    // "RuleKind=X|RuleName=Y|Scope=Board|Minimum=4.00" with the minimum in MIL.
    // It is the only independent statement of the rule values available here.
    struct Case {
        const char* board;
        const char* kit;
    };
    for (const Case& c : {Case{"S5M0PCBA1", "S5M0PCBA"}, Case{"S5M0PCBB1", "S5M0PCBB"}}) {
        if (!haveBoard(c.board) || !QFileInfo::exists(rulRef(c.kit, c.board))) {
            SKIP(std::string("reference board or its .RUL export is not linked: ") + c.board);
        }
        const QString rul = rulRef(c.kit, c.board);
        const PcbDocImportResult imp = importPcbDoc(pcbRef(c.board));
        REQUIRE(imp.ok);

        struct Pair {
            const char* kind;
            const char* param;
        };
        // The four the export states (SolderMaskExpansion/Width/Clearance carry a
        // Minimum, ShortCircuit carries Allowed=0).
        for (const Pair& p : {Pair{"SolderMaskExpansion", "EXPANSION"},
                              Pair{"Width", "MINLIMIT"},
                              Pair{"Clearance", "GAP"}}) {
            const double expectedMil = rulMinimumMil(rul, QString::fromLatin1(p.kind));
            REQUIRE(expectedMil > 0.0);
            const pcb::DesignRule* rule =
                imp.ruleSet.byName(QString::fromLatin1(p.kind));
            REQUIRE(rule);
            const double gotMm = rule->mm(QString::fromLatin1(p.param), -1.0);
            INFO("kind " << p.kind << " param " << p.param << " rul " << expectedMil << " mil");
            CHECK(gotMm == Catch::Approx(expectedMil * 0.0254).epsilon(1e-6));
            CHECK(rule->raw(QString::fromLatin1(p.param)).endsWith(QLatin1String("mil")));
        }
        const pcb::DesignRule* sc = imp.ruleSet.byName(QStringLiteral("ShortCircuit"));
        REQUIRE(sc);
        CHECK_FALSE(sc->flag(QStringLiteral("ALLOWED"), true)); // .RUL: Allowed=0
    }
}

TEST_CASE("PCB design rules: the real priority ladders resolve on the real boards", "[pcb][s6]")
{
    if (!haveBoard("S5M0PCBA1")) {
        SKIP("reference board not linked: S5M0PCBA1");
    }
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);

    // PolygonConnect: a via is claimed by the IsVia rule at priority 1, a pad by
    // the catch-all at priority 2. Same net, same board, two answers — and the
    // priority is what decides.
    pcb::ScopeSubject via;
    via.isVia = true;
    via.net = QStringLiteral("GND");
    const pcb::RuleResolution rv = imp.ruleSet.resolve(QStringLiteral("PolygonConnect"), via);
    CHECK(rv.ruleName == QLatin1String("PolygonConnect"));
    CHECK(rv.priority == 1);

    pcb::ScopeSubject pad;
    pad.isPad = true;
    pad.net = QStringLiteral("GND");
    const pcb::RuleResolution rp = imp.ruleSet.resolve(QStringLiteral("PolygonConnect"), pad);
    CHECK(rp.ruleName == QLatin1String("PolygonConnect_1"));
    CHECK(rp.priority == 2);
    CHECK_FALSE(rp.conflict);

    // The FanoutControl ladder: priority 1 for a BGA, but IsBGA is NOT evaluated
    // by this model, so the answer is the catch-all and the four unread scopes
    // are named. An empty answer would have hidden exactly that gap.
    const pcb::RuleResolution fan = imp.ruleSet.resolve(QStringLiteral("FanoutControl"), pad);
    CHECK(fan.ruleName == QLatin1String("Fanout_Default"));
    CHECK(fan.priority == 5);
    CHECK(fan.excluded.size() == 4);

    // Clearance / Width are board-wide here: one rule each, GAP and limits typed
    // in millimetres from the file's own "mil" suffixes.
    const pcb::RuleResolution cl = imp.ruleSet.resolve(QStringLiteral("Clearance"), pad);
    CHECK(cl.ruleName == QLatin1String("Clearance"));
    CHECK(imp.ruleSet.byName(cl.ruleName)->netScope == QLatin1String("DifferentNets"));
    CHECK(imp.ruleSet.byName(cl.ruleName)->mm(QStringLiteral("GAP"), -1.0)
          == Catch::Approx(0.1016).epsilon(1e-9));
    const pcb::RuleResolution wd = imp.ruleSet.resolve(QStringLiteral("Width"), pad);
    CHECK(wd.ruleName == QLatin1String("Width"));
    CHECK(imp.ruleSet.byName(wd.ruleName)->mm(QStringLiteral("MINLIMIT"), -1.0)
          == Catch::Approx(0.1016).epsilon(1e-9));
    CHECK(imp.ruleSet.byName(wd.ruleName)->mm(QStringLiteral("MAXLIMIT"), -1.0)
          == Catch::Approx(38.1).epsilon(1e-9));
}

TEST_CASE("PCB DRC: the two boards are clean against the rules they declare", "[pcb][s6]")
{
    // A claim that can fail, and did: before an oval pad was drawn as the
    // stadium it is (shape 1 with two different sides), R102.2 of PCBA1 swelled
    // by 0.15 mm and produced 16 phantom clearance breaches at 4 mil. With the
    // pad drawn right, both boards sit exactly ON their rule — no pair below it.
    struct Expected {
        const char* board;
        int widthObjects;
        int pairsAbove;
        // PCB-POURS-B — the pours the file states, counted as MEASURED copper.
        int poursMeasured;
        int pourPairsAbove;
    };
    for (const Expected& e : {Expected{"S5M0PCBA1", 400, 250000, 288, 99000},
                              Expected{"S5M0PCBB1", 361, 300000, 244, 70000}}) {
        if (!haveBoard(e.board)) {
            SKIP(std::string("reference board not linked: ") + e.board);
        }
        const PcbDocImportResult imp = importPcbDoc(pcbRef(e.board));
        REQUIRE(imp.ok);
        const pcb::DrcReport rep = pcb::runDrc(*imp.document, imp.classSet, imp.ruleSet);

        CHECK(rep.widthObjects == e.widthObjects);
        CHECK(rep.widthChecked == e.widthObjects);
        CHECK(rep.widthViolations == 0);
        CHECK(rep.widthRule == QLatin1String("Width"));
        // The narrowest track on both boards is 8 mil (0.2032 mm), above the
        // 4 mil minimum the rule states.
        CHECK(rep.narrowestTrack > 0.1016);
        CHECK(rep.narrowestTrack < 0.3);

        CHECK(rep.clearanceViolations == 0);
        CHECK(rep.clearanceRule == QLatin1String("Clearance"));
        CHECK(rep.clearancePairs > e.pairsAbove);
        // The closest pair sits ON the rule: 4 mil = 0.1016 mm, within one file
        // unit (2.54e-5 mm). A model that lost a shape or a layer would come out
        // either far below (phantom breach) or far above (a missed object).
        CHECK(rep.minClearance == Catch::Approx(0.1016).margin(2.6e-5));
        CHECK_FALSE(rep.minClearanceNets.isEmpty());
        CHECK(rep.violations.empty());

        // PCB-POURS-B — THE POURS ARE COPPER, and the counters say so. Before this
        // card every one of them was skipped ("regions are read as outlines and
        // cannot be measured") and the board was never measured against them; now
        // the same fill is measured on its boundary, the pair count grows by tens
        // of thousands, and the verdict does not move.
        CHECK(rep.poursMeasured == e.poursMeasured);
        CHECK(rep.pourPairs > e.pourPairsAbove);
        CHECK(rep.pourPairs < rep.clearancePairs);
        // The few pour records that carry no net (or sit on no copper layer) are
        // COUNTED as not measured — never dropped in silence.
        CHECK(rep.poursSkipped > 0);
        CHECK(rep.poursMeasured + rep.poursSkipped > e.poursMeasured);

        // What the check does NOT cover is named, not hidden: the pours are
        // measured, the blind spot of a boundary distance is written down, and the
        // old "cannot be measured" sentence is gone.
        bool poursMeasuredNamed = false;
        bool blindSpotNamed = false;
        bool oldLieGone = true;
        for (const QString& w : rep.warnings) {
            poursMeasuredNamed = poursMeasuredNamed || w.contains(QLatin1String("measured as copper"));
            blindSpotNamed = blindSpotNamed || w.contains(QLatin1String("INSIDE a pour"));
            oldLieGone = oldLieGone && !w.contains(QLatin1String("cannot be measured"));
        }
        CHECK(poursMeasuredNamed);
        CHECK(blindSpotNamed);
        CHECK(oldLieGone);
    }
}

TEST_CASE("PCB DRC: an oval pad keeps both of its sides, so the DRC can trust it", "[pcb][s6]")
{
    // Pad shape 1 with two different sides is an OVAL, not a circle. Drawn as a
    // circle of radius max/2 it would swell by (max-min)/2 on the short axis —
    // 0.15 mm on R102.2 of S5M0PCBA1, which is more than the whole 4 mil
    // clearance rule and produced 16 phantom breaches. The pad's own bounding
    // box is the proof: 0.6 x 0.9 mm rotated 90 degrees must read 0.9 x 0.6.
    if (!haveBoard("S5M0PCBA1")) {
        SKIP("reference board not linked: S5M0PCBA1");
    }
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    bool found = false;
    for (const EntityId id : imp.document->drawOrder()) {
        const Entity* e = imp.document->entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (x.value(QStringLiteral("pcb.comp")).toString() != QLatin1String("R102")
            || x.value(QStringLiteral("pcb.pad")).toString() != QLatin1String("2"))
            continue;
        const BBox2d b = e->bounds();
        found = true;
        CHECK(b.width() == Catch::Approx(0.9).margin(1e-6));
        CHECK(b.height() == Catch::Approx(0.6).margin(1e-6));
        break;
    }
    CHECK(found);
}

TEST_CASE("PCB design model: a saved .vkd gives back the rules of the board", "[pcb][s6]")
{
    if (!haveBoard("S5M0PCBB1")) {
        SKIP("reference board not linked: S5M0PCBB1");
    }
    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBB1"));
    REQUIRE(imp.ok);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("board.vkd"));
    QString error;
    REQUIRE(NativeStore::save(*imp.document, path, error));
    const std::unique_ptr<Document> back = NativeStore::load(path, error);
    REQUIRE(back);
    REQUIRE(back->hasPcbDesign());

    pcb::NetClassSet classes;
    pcb::DesignRuleSet rules;
    pcb::pcbDesignFromJson(back->pcbDesign(), classes, rules);
    CHECK(rules.size() == imp.ruleSet.size());
    CHECK(classes.size() == imp.classSet.size());
    const pcb::DesignRule* cl = rules.byName(QStringLiteral("Clearance"));
    REQUIRE(cl);
    CHECK(cl->mm(QStringLiteral("GAP"), -1.0) == Catch::Approx(0.1016).epsilon(1e-9));
    // And the rule still resolves against the reloaded classes.
    pcb::ScopeSubject pad;
    pad.isPad = true;
    CHECK(rules.resolve(QStringLiteral("Clearance"), pad).ruleName == QLatin1String("Clearance"));

    // A document that is not a board stays without a design model.
    Document plain;
    CHECK_FALSE(plain.hasPcbDesign());
}

// ------------------------------------------------------- pours are copper (B)
//
// PCB-POURS-B (t_a1f0727d). Before this card `PCBDRC` said "293 pour object(s)
// skipped: regions are read as outlines and cannot be measured", i.e. the fill a
// .PcbDoc states was not copper for the check that guards every routing card.
// These three cases are the contract that replaces that sentence:
//
//   * a pour written where the FILE puts it is measured, and a pour whose copper
//     really is 0.05 mm from another net is NAMED with both ids (without this a
//     DRC that never finds anything is indistinguishable from a DRC that
//     measures nothing);
//   * a fill computed by `computeFill` lands EXACTLY on the rule and passes its
//     own DRC — that is the tolerance question the card left open, answered by
//     measurement: no pour-specific tolerance is needed, the comparison stays
//     `d < gap - kDrcToleranceMm`;
//   * on the reference board, a computed fill is measured at scale and the
//     verdict does not move;
//   * a pad whose copper on a layer comes from its per-layer TABLE has all four
//     of its sides measured (the neighbour defect the card named: `objOnLayer`
//     rebuilt the outline without closing it).

namespace {

// A board whose only rule is a Clearance gap. The gap is the test's, so every
// assertion below can be stated in millimetres.
void setClearanceGap(Document& doc, double gapMm)
{
    pcb::NetClassSet classes;
    pcb::DesignRuleSet rules;
    pcb::DesignRule cl = makeRule(QStringLiteral("Clearance"), QStringLiteral("Clearance"), 1,
                                  QStringLiteral("All"), QStringLiteral("All"));
    cl.netScope = QStringLiteral("DifferentNets");
    cl.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"),
                                           QStringLiteral("%1mm").arg(gapMm, 0, 'f', 4)));
    rules.rules.push_back(cl);
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, rules));
}

// A closed copper ring, written exactly the way the .PcbDoc importer and PCBPOLY
// write a pour: role + net + layer on a CLOSED polyline of width 0. It does NOT
// go through `computeFill` on purpose — this is the copper the FILE states, and
// the DRC has to measure it as it is.
EntityId writeRing(Document& doc, const std::vector<std::pair<double, double>>& pts,
                   const QString& role, const QString& net, int layer, double width = 0.0)
{
    std::vector<PolyVertex> verts;
    for (const auto& p : pts)
        verts.push_back(PolyVertex{Vec2d{p.first, p.second}, 0.0});
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), true);
    if (width > 0.0)
        poly->setWidth(width);
    poly->setExtraValue(QStringLiteral("pcb.role"), role);
    poly->setExtraValue(QStringLiteral("pcb.net"), net);
    poly->setExtraValue(QStringLiteral("pcb.layer"), layer);
    return doc.addEntity(std::move(poly));
}

EntityId writeRectPad(Document& doc, const Vec2d& centre, double w, double h, const QString& net,
                      int layer = 1)
{
    const double x0 = centre.x - w / 2.0, x1 = centre.x + w / 2.0;
    const double y0 = centre.y - h / 2.0, y1 = centre.y + h / 2.0;
    return writeRing(doc, {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, QStringLiteral("pad"), net,
                     layer);
}

} // namespace

TEST_CASE("PCB DRC: a pour's copper is measured, and one 0.05 mm off is NAMED",
          "[pcb][pour]")
{
    Document doc;
    setClearanceGap(doc, 0.2);
    EntityId pad = kInvalidEntityId;
    EntityId pour = kInvalidEntityId;
    doc.beginTransaction(QStringLiteral("board"));
    pcb::ensureBoardLayer(doc, 1);
    // The pad is 0.05 mm BELOW the pour's bottom edge, and the pour's ring is
    // written so that THIS edge is the closing one (last vertex → first): a ring
    // the model forgot to close would report nothing here, so the case also pins
    // that the closing side exists.
    pad = writeRectPad(doc, {5.0, 9.65}, 1.0, 0.6, QStringLiteral("VCC"));
    pour = writeRing(doc, {{0.0, 10.0}, {10.0, 10.0}, {10.0, 20.0}, {0.0, 20.0}},
                     QStringLiteral("region"), QStringLiteral("GND"), 1);
    doc.commitTransaction();

    pcb::NetClassSet classes;
    pcb::DesignRuleSet rules;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, rules);
    const pcb::DrcReport rep = pcb::runDrc(doc, classes, rules);

    // The pour is a measured object, not a skip.
    CHECK(rep.poursMeasured == 1);
    CHECK(rep.poursSkipped == 0);
    CHECK(rep.pourPairs == 1);
    CHECK(rep.clearancePairs == 1);

    // And the copper 0.05 mm away is a violation, attributed to BOTH objects.
    REQUIRE(rep.clearanceViolations == 1);
    REQUIRE(rep.violations.size() == 1);
    const pcb::DrcViolation& v = rep.violations.front();
    CHECK(v.check == QLatin1String("clearance"));
    CHECK(v.idA == pad);
    CHECK(v.idB == pour);
    CHECK(v.netA == QLatin1String("VCC"));
    CHECK(v.netB == QLatin1String("GND"));
    CHECK(v.measured == Catch::Approx(0.05).margin(1e-6));
    CHECK(v.required == Catch::Approx(0.2).margin(1e-9));
    // A pour is a FILL in the clearance vocabulary, not a pad: the pair says so.
    CHECK(v.pair == QLatin1String("pad/fill"));
    CHECK(v.layer == 1);
    // The violation names the copper it is about ("pour"), not just a distance.
    CHECK(v.detail.contains(QLatin1String("pour")));

    // The report does NOT say a pour cannot be measured any more.
    for (const QString& w : rep.warnings)
        CHECK_FALSE(w.contains(QLatin1String("cannot be measured")));

    // AND THE ROUTER'S GUARDRAIL SEES IT TOO. `blockingCopper` is what the routing
    // probe, the gloss and CROSS plan against; it reads the same object table, so a
    // pour is an obstacle there as well — named as a POUR, with the clearance it
    // asks. (Without this the DRC would measure a pour the router happily routed
    // through, which is the false clean this card exists to end.)
    pcb::NetClassSet probeClasses;
    pcb::RuleLibrary probeLib;
    pcb::ClearanceMatrix noMatrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), probeClasses, probeLib, noMatrix);
    const std::vector<pcb::BlockingCopper> blocked = pcb::blockingCopper(
        doc, {0.5, 9.85}, {9.5, 9.85}, 0.2, QStringLiteral("VCC"), 1, probeClasses, probeLib,
        noMatrix);
    REQUIRE_FALSE(blocked.empty());
    CHECK(blocked.front().role == QLatin1String("region"));
    CHECK(blocked.front().net == QLatin1String("GND"));
    CHECK(blocked.front().label == QLatin1String("pour"));
    CHECK(blocked.front().required == Catch::Approx(0.2).margin(1e-9));
    CHECK(blocked.front().distance == Catch::Approx(0.05).margin(1e-6));
}

TEST_CASE("PCB DRC: a fill computed here lands exactly on the rule and passes its own check",
          "[pcb][pour]")
{
    // THE TOLERANCE QUESTION THE CARD LEFT OPEN, answered by measurement. The
    // board's 4 mil rule sits exactly where the file's own fill sits (0.1015978
    // mm for a 0.1016 mm rule), so a fill this editor computes has to land ON the
    // rule without tipping into it. Measured here: `computeFill` insets the copper
    // by the clearance EXACTLY, and `runDrc` passes it with the comparison it has
    // always had (`d < gap - kDrcToleranceMm`) — no pour-specific tolerance, no
    // half-clearance discount.
    Document doc;
    setClearanceGap(doc, 0.2);
    doc.beginTransaction(QStringLiteral("board"));
    pcb::ensureBoardLayer(doc, 1);
    // A pad just outside the contour, 0.05 mm from its right edge: the fill is
    // the contour minus that pad grown by 0.2, so its boundary lands exactly
    // 0.2 mm from the pad's copper. The zone's own net needs a piece of copper of
    // its own (createZone refuses a net the document does not carry), so a GND
    // pad sits well outside the contour.
    writeRectPad(doc, {10.55, 5.0}, 1.0, 1.0, QStringLiteral("VCC"));
    writeRectPad(doc, {5.0, -5.0}, 1.0, 1.0, QStringLiteral("GND"));
    doc.commitTransaction();

    pcb::ZoneRules zr = pcb::zoneRulesFrom(doc);
    doc.beginTransaction(QStringLiteral("PCBPOLY"));
    const pcb::ZoneReport zone = pcb::createZone(
        doc, zr, QStringLiteral("GND"), 1, {{0.0, 0.0}, {10.0, 0.0}, {10.0, 10.0}, {0.0, 10.0}});
    REQUIRE(zone.ok);
    doc.commitTransaction();
    // The fill really was inset (a fill that is the contour would prove nothing).
    CHECK(zone.fillArea < 99.9);
    CHECK(zone.fillArea > 99.0);

    pcb::NetClassSet classes;
    pcb::DesignRuleSet rules;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, rules);
    const pcb::DrcReport rep = pcb::runDrc(doc, classes, rules);
    CHECK(rep.poursMeasured == zone.islands + zone.holes);
    CHECK(rep.pourPairs >= 1);
    CHECK(rep.clearanceViolations == 0);
    CHECK(rep.violations.empty());
    // The closest pair is the fill against that pad, ON the rule.
    CHECK(rep.minClearance == Catch::Approx(0.2).margin(2.6e-5));
    CHECK(rep.minClearancePair == QLatin1String("pad/fill"));
}

TEST_CASE("PCB DRC: on S5M0PCBA1 a computed fill is measured and the verdict holds",
          "[pcb][pour][board]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("reference board not linked: S5M0PCBA1");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;
    pcb::ZoneRules zr = pcb::zoneRulesFrom(doc);

    const pcb::DrcReport before = pcb::runDrc(doc, imp.classSet, imp.ruleSet);
    REQUIRE(before.clearanceViolations == 0);
    REQUIRE(before.poursMeasured == 288);

    // A 6 x 6 mm zone over the top-left power area, in a dense neighbourhood: the
    // contour comes within 0.05 mm of foreign copper, so the fill is bitten by
    // several clearances at once — the case that had the fill engine leaving
    // residue (measured 0.0500 mm where the rule asks 0.1016, fixed in the same
    // card: the tools are now subtracted one at a time, pcb/Polygon.cpp).
    doc.beginTransaction(QStringLiteral("PCBPOLY"));
    const pcb::ZoneReport zone = pcb::createZone(
        doc, zr, QStringLiteral("GND"), 1,
        {{134.5, 29.7}, {140.5, 29.7}, {140.5, 35.7}, {134.5, 35.7}});
    REQUIRE(zone.ok);
    doc.commitTransaction();
    REQUIRE(zone.islands == 1);
    CHECK(zone.fillArea < 36.0); // it really was bitten into

    const pcb::DrcReport after = pcb::runDrc(doc, imp.classSet, imp.ruleSet);
    CHECK(after.poursMeasured == before.poursMeasured + zone.islands + zone.holes);
    CHECK(after.pourPairs > before.pourPairs);
    CHECK(after.clearanceViolations == 0);
    CHECK(after.violations.empty());
    // The board's own verdict is untouched: still ON its 4 mil rule.
    CHECK(after.minClearance == Catch::Approx(0.1016).margin(2.6e-5));
}

TEST_CASE("PCB DRC: a pad's per-layer copper has FOUR sides, not three", "[pcb][pour]")
{
    // THE NEIGHBOUR DEFECT THE CARD NAMED. `objOnLayer` rebuilds a pad's outline
    // from its per-layer table with `padGeometry`, which returns the boundary
    // WITHOUT repeating the first point, and `Obj::build` only makes the segments
    // i→i+1: the side from the last vertex back to the first was never measured.
    // The track below is 0.05 mm from exactly that side (the LEFT one, which the
    // ring closes), so a model with three sides reports nothing and this case
    // fails before the fix.
    Document doc;
    setClearanceGap(doc, 0.2);
    EntityId pad = kInvalidEntityId;
    EntityId track = kInvalidEntityId;
    doc.beginTransaction(QStringLiteral("board"));
    pcb::ensureBoardLayer(doc, 1);
    pcb::ensureBoardLayer(doc, 2);

    // The pad as drawn: 1 x 1 mm, on TOP. Its table says 2 x 1.6 mm on MID1, so
    // the layer-2 copper is the table's outline, built by `objOnLayer`.
    {
        const Vec2d c{5.0, 5.0};
        const double x0 = c.x - 0.5, x1 = c.x + 0.5, y0 = c.y - 0.5, y1 = c.y + 0.5;
        std::vector<PolyVertex> verts{PolyVertex{Vec2d{x0, y0}, 0.0}, PolyVertex{Vec2d{x1, y0}, 0.0},
                                      PolyVertex{Vec2d{x1, y1}, 0.0}, PolyVertex{Vec2d{x0, y1}, 0.0}};
        auto poly = std::make_unique<PolylineEntity>(std::move(verts), true);
        poly->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
        poly->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("VCC"));
        poly->setExtraValue(QStringLiteral("pcb.layer"), 1);
        poly->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("U1"));
        poly->setExtraValue(QStringLiteral("pcb.pad"), QStringLiteral("1"));
        pcb::PadStack stack;
        pcb::PadLayerEntry mid;
        mid.hasSize = true;
        mid.size = pcb::PadSize{2.0, 1.6};
        stack.setEntry(2, mid);
        pcb::setPadStack(*poly, stack);
        pad = doc.addEntity(std::move(poly));
    }
    // GND on MID1, SHORT and centred on the middle of the pad's LEFT side: the
    // pad is 2 mm wide there, so its left copper is x = 4.0 and the track's edge
    // is x = 3.95. It is short on purpose — a track running past the side's
    // CORNERS would be caught by the point-to-corner distance even with the side
    // missing, which is exactly the hole this case has to see.
    track = writeRing(doc, {{3.85, 4.8}, {3.85, 5.2}}, QStringLiteral("track"), QStringLiteral("GND"), 2,
                      0.2);
    doc.commitTransaction();

    pcb::NetClassSet classes;
    pcb::DesignRuleSet rules;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, rules);
    const pcb::DrcReport rep = pcb::runDrc(doc, classes, rules);
    // The pair was measured with the layer's own copper, not the drawn size.
    CHECK(rep.padsWithStack == 1);
    CHECK(rep.clearancePerLayer >= 1);
    CHECK(rep.clearanceViolations == 1);
    REQUIRE(rep.violations.size() == 1);
    CHECK(rep.violations.front().idA == pad);
    CHECK(rep.violations.front().idB == track);
    CHECK(rep.violations.front().layer == 2);
    CHECK(rep.violations.front().measured == Catch::Approx(0.05).margin(1e-6));
}

// ------------------------------------------------------- fill speed (PCB-FILL-SPEED)
//
// Card t_6158cf3b. `cut()` subtracts ONE tool face at a time — that is what made a
// fill free of residue (PCB-POURS-B) and what makes a real pour cost minutes: on
// Z1's own contour of S5M0PCBA1 (12 vertices over the whole ground plane, 3 islands
// and 171 holes in the file) the engine has 1 775 tool faces to subtract, i.e.
// 1 775 boolean operations and 4 m 50 s in release.
//
// The change this case measures: tools whose bounding boxes do NOT overlap are
// grouped into lots and subtracted one `Cut` per lot, because the residue
// PCB-POURS-B chased came from faces that DO overlap. So the case prints, for Z1
// and for four dense zones, the tool count, the BOOLEAN COUNT OF BOTH ENGINES, the
// islands and holes, the area, and a DIGEST OF THE FILL'S GEOMETRY — a faster fill is
// only acceptable if the digest is the same one and the DRC verdict does not move.
// The PCB-POURS-B path stays reachable in the same binary through
// `VIKICAD_FILL_SEQUENTIAL=1` (one `Cut` per tool face), so each dense zone is filled
// twice and the two digests are compared, not assumed. `VIKICAD_FILL_SLOW_PROOF=1`
// adds the same comparison for Z1, which costs the ~6 minutes this card is about.
//
// VIKICAD_FILL_PROBE="x0 y0 x1 y1 ..." switches to a sweep of extra rectangles and
// skips the timed part: that is how the dense sites below were chosen.
//
// Read one run against another:
//   VIKICAD_PROOF_DIR=/tmp/x build/debug/tests/vikicad-tests "[.proof]" 2>&1 \
//       | grep fill-speed

namespace {

QString ringText(const pcb::Ring& r)
{
    QStringList pts;
    for (const Vec2d& p : r)
        pts << QStringLiteral("%1 %2").arg(p.x, 0, 'f', 6).arg(p.y, 0, 'f', 6);
    return pts.join(QLatin1Char(','));
}

// What the fill IS, independent of the order the islands come back in.
QString fillDigest(const pcb::FillResult& f)
{
    QStringList islands;
    for (const pcb::ZoneIsland& isl : f.islands) {
        QStringList holes;
        for (const pcb::Ring& h : isl.holes)
            holes << ringText(h);
        std::sort(holes.begin(), holes.end());
        islands << ringText(isl.outer) + QLatin1Char('|') + holes.join(QLatin1Char('+'));
    }
    std::sort(islands.begin(), islands.end());
    return QString::fromLatin1(QCryptographicHash::hash(islands.join(QLatin1Char(';')).toUtf8(),
                                                        QCryptographicHash::Sha256)
                                   .toHex()
                                   .left(16));
}

// Which islands are orphans, island by island, in the canonical order. `fillDigest`
// covers the geometry only, so a change in the ORPHAN VERDICT needs its own
// comparison — that is the whole subject of PCB-FILL-ORPHAN: the verdict must not
// move while the work does.
QString orphanVerdict(const pcb::FillResult& f)
{
    QStringList v;
    for (const pcb::ZoneIsland& isl : f.islands)
        v << QStringLiteral("%1:%2").arg(isl.area, 0, 'f', 6).arg(int(isl.connected));
    return v.join(QLatin1Char(','));
}

int orphansOf(const pcb::FillResult& f)
{
    return int(std::count_if(f.islands.begin(), f.islands.end(),
                             [](const pcb::ZoneIsland& i) { return !i.connected; }));
}

struct DenseZone {
    const char* name;
    double x0, y0, x1, y1;
};

// Four zones over dense copper on S5M0PCBA1 (pads, a routed power area, the PIC
// fan-out): each is bitten into by several clearances at once, which is the
// population that produced residue before PCB-POURS-B and that a lot-wise cut has
// to reproduce exactly.
const DenseZone kDense[] = {
    {"power", 134.5, 29.7, 140.5, 35.7},
    {"pic", 152.0, 32.0, 158.0, 38.0},
    {"centre", 145.0, 33.0, 150.0, 38.0},
    {"dense", 137.0, 36.0, 143.0, 42.0},
};

size_t holeCount(const pcb::FillResult& f)
{
    size_t n = 0;
    for (const pcb::ZoneIsland& isl : f.islands)
        n += isl.holes.size();
    return n;
}

} // namespace

TEST_CASE("fill speed proof: grouping tools into lots leaves the fill unchanged", "[.proof]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");

    const auto msSince = [](std::chrono::steady_clock::time_point t0) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0)
            .count();
    };

    // A probe sweep, when asked for: one import, computeFill only (it reads).
    const QStringList probe =
        QString::fromLocal8Bit(qgetenv("VIKICAD_FILL_PROBE")).split(QLatin1Char(' '),
                                                                    Qt::SkipEmptyParts);
    if (probe.size() >= 4) {
        const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
        REQUIRE(imp.ok);
        Document& doc = *imp.document;
        const pcb::ZoneRules zr = pcb::zoneRulesFrom(doc);
        const QString net = pcb::zoneNet(doc, QStringLiteral("Z1"));
        const int layer = pcb::zoneLayer(doc, QStringLiteral("Z1"));
        for (int i = 0; i + 3 < probe.size(); i += 4) {
            const pcb::Ring contour{{probe[i].toDouble(), probe[i + 1].toDouble()},
                                    {probe[i + 2].toDouble(), probe[i + 1].toDouble()},
                                    {probe[i + 2].toDouble(), probe[i + 3].toDouble()},
                                    {probe[i].toDouble(), probe[i + 3].toDouble()}};
            const auto t0 = std::chrono::steady_clock::now();
            const pcb::FillResult fill = pcb::computeFill(doc, zr, net, layer, contour);
            std::fprintf(stdout,
                         "fill-probe (%.2f,%.2f)-(%.2f,%.2f): ok=%d tools=%d ops=%d islands=%zu "
                         "holes=%zu area=%.4f digest=%s ms=%lld\n",
                         probe[i].toDouble(), probe[i + 1].toDouble(), probe[i + 2].toDouble(),
                         probe[i + 3].toDouble(), int(fill.ok), fill.obstacles, fill.booleanOps,
                         fill.islands.size(), holeCount(fill), fill.area,
                         fill.ok ? fillDigest(fill).toLatin1().constData() : "-",
                         static_cast<long long>(msSince(t0)));
            std::fflush(stdout);
        }
        SUCCEED();
        return;
    }

    // 1. Z1's own contour: the case that costs minutes.
    {
        const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
        REQUIRE(imp.ok);
        Document& doc = *imp.document;
        const pcb::Ring contour = pcb::zoneContour(doc, QStringLiteral("Z1"));
        REQUIRE(contour.size() == 12);
        const QString net = pcb::zoneNet(doc, QStringLiteral("Z1"));
        const int layer = pcb::zoneLayer(doc, QStringLiteral("Z1"));
        const pcb::ZoneRules zr = pcb::zoneRulesFrom(doc);
        const auto t0 = std::chrono::steady_clock::now();
        const pcb::FillResult fill = pcb::computeFill(doc, zr, net, layer, contour);
        const long long ms = msSince(t0);
        REQUIRE(fill.ok);
        std::fprintf(stdout,
                     "fill-speed Z1: vertices=%zu tools=%d ops=%d islands=%zu holes=%zu "
                     "orphans=%d area=%.4f digest=%s ms=%lld\n",
                     contour.size(), fill.obstacles, fill.booleanOps, fill.islands.size(),
                     holeCount(fill), orphansOf(fill), fill.area,
                     fillDigest(fill).toLatin1().constData(), ms);
        std::fflush(stdout);
        // Z1's own answer, island by island: one connected plane and five slivers
        // between foreign pads that reach no copper of their own net. Pinned because
        // PCB-FILL-ORPHAN rewrote HOW the question is asked (boxes + a zero-distance
        // certificate instead of one distance against the whole net) and the answer
        // is the thing that must not move.
        CHECK(fill.islands.size() == 6);
        CHECK(orphansOf(fill) == 5);
        // The packing PCB-FILL-SPEED shipped (the same lots, each boolean run by a
        // single thread — `VIKICAD_FILL_CUT=lots`) against the one this card ships
        // (same lots, each boolean's pave filler in parallel), on the SAME contour,
        // in the SAME binary and the SAME run. The digest is the judge: a faster
        // engine that moves the fill by one figure is a bug, not a speed-up.
        // VIKICAD_FILL_CUT_PROOF=1, because the slow side costs what the card is
        // about (~35 s here).
        if (qEnvironmentVariableIsSet("VIKICAD_FILL_CUT_PROOF")) {
            qputenv("VIKICAD_FILL_CUT", "lots");
            const auto t3 = std::chrono::steady_clock::now();
            const pcb::FillResult serialCut = pcb::computeFill(doc, zr, net, layer, contour);
            const long long serialCutMs = msSince(t3);
            qunsetenv("VIKICAD_FILL_CUT");
            REQUIRE(serialCut.ok);
            std::fprintf(stdout,
                         "fill-speed Z1 lots-one-thread-at-a-time: ops=%d islands=%zu holes=%zu "
                         "area=%.4f digest=%s verdict=%s ms=%lld\n",
                         serialCut.booleanOps, serialCut.islands.size(), holeCount(serialCut),
                         serialCut.area, fillDigest(serialCut).toLatin1().constData(),
                         orphanVerdict(serialCut).toLatin1().constData(), serialCutMs);
            std::fflush(stdout);
            CHECK(fillDigest(serialCut) == fillDigest(fill));
            CHECK(serialCut.area == Catch::Approx(fill.area).margin(1e-6));
            CHECK(serialCut.booleanOps == fill.booleanOps);
            CHECK(orphanVerdict(serialCut) == orphanVerdict(fill));
        }
        // The same fill through the PCB-POURS-B path (one `Cut` per tool face), on the
        // same binary. It costs the ~6 minutes this card is about, so it is asked for:
        // VIKICAD_FILL_SLOW_PROOF=1.
        if (qEnvironmentVariableIsSet("VIKICAD_FILL_SLOW_PROOF")) {
            qputenv("VIKICAD_FILL_SEQUENTIAL", "1");
            const auto t1 = std::chrono::steady_clock::now();
            const pcb::FillResult slow = pcb::computeFill(doc, zr, net, layer, contour);
            const long long slowMs = msSince(t1);
            qunsetenv("VIKICAD_FILL_SEQUENTIAL");
            REQUIRE(slow.ok);
            std::fprintf(stdout,
                         "fill-speed Z1 sequential: tools=%d ops=%d islands=%zu holes=%zu "
                         "area=%.4f digest=%s ms=%lld\n",
                         slow.obstacles, slow.booleanOps, slow.islands.size(), holeCount(slow),
                         slow.area, fillDigest(slow).toLatin1().constData(), slowMs);
            std::fflush(stdout);
            CHECK(fillDigest(slow) == fillDigest(fill));
            CHECK(slow.area == Catch::Approx(fill.area).margin(1e-6));

            // And the OTHER half of the old engine — PCB-POURS-B's orphan test, one
            // distance against the whole net at once. Same verdicts, island by island,
            // measured in the same run instead of trusted (VIKICAD_FILL_ORPHAN_SLOW).
            qputenv("VIKICAD_FILL_ORPHAN_SLOW", "1");
            const auto t2 = std::chrono::steady_clock::now();
            const pcb::FillResult slowOrphan = pcb::computeFill(doc, zr, net, layer, contour);
            const long long slowOrphanMs = msSince(t2);
            qunsetenv("VIKICAD_FILL_ORPHAN_SLOW");
            REQUIRE(slowOrphan.ok);
            std::fprintf(stdout,
                         "fill-speed Z1 whole-net orphan test: islands=%zu orphans=%d "
                         "area=%.4f digest=%s verdict=%s ms=%lld\n",
                         slowOrphan.islands.size(), orphansOf(slowOrphan), slowOrphan.area,
                         fillDigest(slowOrphan).toLatin1().constData(),
                         orphanVerdict(slowOrphan).toLatin1().constData(), slowOrphanMs);
            std::fflush(stdout);
            CHECK(fillDigest(slowOrphan) == fillDigest(fill));
            CHECK(slowOrphan.area == Catch::Approx(fill.area).margin(1e-6));
            CHECK(orphanVerdict(slowOrphan) == orphanVerdict(fill));
        }
    }

    // 2. Dense zones: each one filled by BOTH engines on the same import, then written
    //    as a zone and measured by the board's own DRC — so "the same fill" also means
    //    "the same verdict about it". These are the population PCB-POURS-B chose its
    //    four residue contours from: a site is dense when several clearances bite into
    //    it at once, which is what a batch of overlapping tools has to reproduce
    //    exactly.
    for (const DenseZone& z : kDense) {
        const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
        REQUIRE(imp.ok);
        Document& doc = *imp.document;
        const pcb::ZoneRules zr = pcb::zoneRulesFrom(doc);
        const QString net = QStringLiteral("GND");
        const pcb::Ring contour{{z.x0, z.y0}, {z.x1, z.y0}, {z.x1, z.y1}, {z.x0, z.y1}};
        qputenv("VIKICAD_FILL_SEQUENTIAL", "1");
        const pcb::FillResult seq = pcb::computeFill(doc, zr, net, 1, contour);
        qunsetenv("VIKICAD_FILL_SEQUENTIAL");
        // The same contour through the OLD orphan test as well: on these four zones it
        // measures in milliseconds (a 6×6 mm island against 92 shapes), so the whole
        // card's orphan verdicts are compared old against new, not just Z1's.
        qputenv("VIKICAD_FILL_ORPHAN_SLOW", "1");
        const pcb::FillResult seqOrphan = pcb::computeFill(doc, zr, net, 1, contour);
        qunsetenv("VIKICAD_FILL_ORPHAN_SLOW");
        const auto t0 = std::chrono::steady_clock::now();
        const pcb::FillResult fill = pcb::computeFill(doc, zr, net, 1, contour);
        const long long computeMs = msSince(t0);
        doc.beginTransaction(QStringLiteral("PCBPOLY"));
        const pcb::ZoneReport zone = pcb::createZone(doc, zr, net, 1, contour);
        REQUIRE(zone.ok);
        doc.commitTransaction();
        const pcb::DrcReport drc = pcb::runDrc(doc, imp.classSet, imp.ruleSet);
        std::fprintf(stdout,
                     "fill-speed %s: zones=(%.2f,%.2f)-(%.2f,%.2f) tools=%d ops=%d/%d "
                     "islands=%d holes=%d area=%.4f digest=%s seq_digest=%s violations=%d "
                     "closest=%.4f pourPairs=%d compute_ms=%lld\n",
                     z.name, z.x0, z.y0, z.x1, z.y1, fill.obstacles, fill.booleanOps,
                     seq.booleanOps, zone.islands, zone.holes, zone.fillArea,
                     fill.ok ? fillDigest(fill).toLatin1().constData() : "-",
                     seq.ok ? fillDigest(seq).toLatin1().constData() : "-",
                     drc.clearanceViolations, drc.minClearance, drc.pourPairs,
                     static_cast<long long>(computeMs));
        std::fflush(stdout);
        REQUIRE(seq.ok);
        REQUIRE(fill.ok);
        // The lots must be strictly fewer booleans, and must land on the SAME fill.
        CHECK(fill.booleanOps < seq.booleanOps);
        CHECK(fillDigest(fill) == fillDigest(seq));
        CHECK(fill.area == Catch::Approx(seq.area).margin(1e-6));
        CHECK(fill.islands.size() == seq.islands.size());
        CHECK(holeCount(fill) == holeCount(seq));
        // And the board's own guard reads the fill as one properly inset island.
        CHECK(drc.clearanceViolations == 0);
        CHECK(zone.islands == 1);
        // One island, and it reaches copper of its own net — the same answer the old
        // whole-net distance gave, on every one of the four.
        CHECK(orphansOf(fill) == 0);
        CHECK(orphanVerdict(seqOrphan) == orphanVerdict(fill));
    }
    SUCCEED();
}
