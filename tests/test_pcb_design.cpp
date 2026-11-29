#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>

#include "doc/Document.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "pcb/DesignRules.h"
#include "pcb/Drc.h"
#include "pcb/NetClass.h"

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
    };
    for (const Expected& e : {Expected{"S5M0PCBA1", 400, 130000},
                              Expected{"S5M0PCBB1", 361, 150000}}) {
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

        // What the check does NOT cover is named, not hidden.
        bool poursNamed = false;
        for (const QString& w : rep.warnings)
            poursNamed = poursNamed || w.contains(QLatin1String("pour"));
        CHECK(poursNamed);
        CHECK(rep.poursSkipped > 0);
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
