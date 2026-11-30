#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <cmath>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/SchDocIo.h"
#include "pcb/Constraints.h"
#include "pcb/Drc.h"
#include "pcb/NetClass.h"
#include "pcb/RuleSets.h"

// M5c — CONSTRAINTS STATED ON THE SCHEMATIC, CARRIED BY THE PROJECT DOCUMENT
// (the third of the three gaps R1 left open against KiCad 9; see
// docs/manques-altium-vs-kicad9-2026-11-29.md).
//
// Every claim is built so that it can FAIL:
//   * THE DRC FOLLOWS THE DIRECTIVE: the same 0.15 mm track passes against the
//     board's 0.10 mm rule, is REFUSED once the schematic states 0.30 mm, and a
//     0.30 mm track passes again — so the value really comes from the directive
//     and not from the rule that was already there;
//   * A CONFLICT IS NAMED: 0.30 mm on the schematic against a 0.20 mm board rule
//     produces a conflict carrying both origins, both values and the winner,
//     and the DRC message says who stated the bound;
//   * THE LADDER CUTS BOTH WAYS: a NET directive outranks a board-wide rule, a
//     NET-scoped board rule outranks a CLASS directive, and equal specificity
//     is decided for the schematic with that reason written down. It is not
//     "the schematic always wins";
//   * A TIE PICKS NOBODY: two directives at the same specificity that disagree
//     are both named, neither is applied, and the board rule keeps applying;
//   * THE DOCUMENT IS THE TRANSPORT: the directive survives save/open of the
//     .vkd (no ECO, no second copy), and the .SchDoc it was placed on is
//     byte-identical afterwards (sha256 before/after);
//   * NO DIRECTIVE, NO CHANGE: a board with no directive keeps the exact S6
//     numbers (the counters are asserted, not eyeballed).
//
// The reference schematic lives outside the repository; that case SKIPS when it
// is absent, it never goes red.

using namespace viki;

namespace {

const char* kSchRef = "/home/lex/computer/sch-ref";

QString schRef(const char* file)
{
    return QString::fromLatin1(kSchRef) + QLatin1Char('/') + QLatin1String(file);
}

struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("test")); }
    ~OpenTx() { doc.commitTransaction(); }
};

// One track of the given width on net `net`, layer 1, from (-5,0) to (5,0).
EntityId addTrack(Document& doc, const QString& net, double width)
{
    std::vector<PolyVertex> verts{PolyVertex{Vec2d{-5.0, 0.0}, 0.0},
                                  PolyVertex{Vec2d{5.0, 0.0}, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), false);
    p->setWidth(width);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    p->setExtraValue(QStringLiteral("pcb.net"), net);
    p->setExtraValue(QStringLiteral("pcb.layer"), 1);
    return doc.addEntity(std::move(p));
}

// The directive exactly as the command writes it: a visible text entity whose
// extra() bag carries the four sch.constraint* tags.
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

pcb::DesignRule widthRule(const QString& name, const QString& minLimit,
                          const QString& scope1 = QStringLiteral("All"),
                          const QString& scope2 = QStringLiteral("All"))
{
    pcb::DesignRule r;
    r.kind = QStringLiteral("Width");
    r.name = name;
    r.priority = 1;
    r.netScope = QStringLiteral("AnyNet");
    r.scope1 = scope1;
    r.scope2 = scope2;
    r.params.push_back(pcb::makeRuleParam(QStringLiteral("MINLIMIT"), minLimit));
    return r;
}

pcb::RuleLibrary libraryOf(const pcb::DesignRule& rule)
{
    pcb::RuleLibrary lib;
    pcb::RuleSet s;
    s.name = QStringLiteral("board-test");
    s.priority = 1;
    s.applied = true;
    s.source = QStringLiteral("test");
    s.rules.rules.push_back(rule);
    lib.add(s);
    return lib;
}

pcb::ScopeSubject netSubject(const QString& net, const QString& netClass = QString())
{
    pcb::ScopeSubject s;
    s.net = net;
    s.netClass = netClass;
    s.isTrack = true;
    return s;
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

QByteArray sha256(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex();
}

} // namespace

TEST_CASE("M5c: a width directive stated on the schematic is what the DRC measures against",
          "[pcb][constraints]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, QStringLiteral("+3V3"), 0.15);
    }
    pcb::NetClassSet classes;
    const pcb::RuleLibrary lib = libraryOf(widthRule(QStringLiteral("Width"), QStringLiteral("0.10mm")));

    // 1. No directive: the board's own 0.10 mm rule answers and a 0.15 mm track
    //    conforms. Nothing comes from the schematic — the counters say so.
    const pcb::DrcReport before = pcb::runDrc(doc, classes, lib);
    CHECK(before.widthChecked == 1);
    CHECK(before.widthViolations == 0);
    CHECK(before.widthFromSchema == 0);
    CHECK(before.constraintConflicts == 0);
    CHECK(before.warnings.isEmpty());

    // 2. The schematic states 0.30 mm on that net. Same geometry, same rule:
    //    the track is now refused, and the bound is attributed to the directive.
    EntityId directive = 0;
    {
        OpenTx tx(doc);
        directive = addDirective(doc, QStringLiteral("width"), QStringLiteral("net"),
                                 QStringLiteral("+3V3"), 0.30);
    }
    REQUIRE(directive != kInvalidEntityId);

    const pcb::DrcReport after = pcb::runDrc(doc, classes, lib);
    CHECK(after.widthChecked == 1);
    CHECK(after.widthViolations == 1);
    CHECK(after.widthFromSchema == 1);
    REQUIRE(after.violations.size() == 1);
    CHECK(after.violations.front().measured == Catch::Approx(0.15).margin(1e-9));
    CHECK(after.violations.front().required == Catch::Approx(0.30).margin(1e-9));
    CHECK(after.violations.front().fromSchema);
    CHECK(after.violations.front().schemaOrigin.contains(QLatin1String("+3V3")));
    // 0.30 against the board's 0.10 is a disagreement, and it is named once.
    CHECK(after.constraintConflicts == 1);
    REQUIRE_FALSE(after.warnings.isEmpty());
    CHECK(after.warnings.front().contains(QLatin1String("constraint conflict on net +3V3")));
    CHECK(after.warnings.front().contains(QLatin1String("schematic directive")));
    CHECK(after.warnings.front().contains(QLatin1String("0.3000")));
    CHECK(after.warnings.front().contains(QLatin1String("0.1000")));
    CHECK(after.warnings.front().contains(QLatin1String("winner: schema")));

    // The message a human reads names the origin, not just a number.
    const QString text = pcb::drcToText(after, QStringLiteral("test board"));
    CHECK(text.contains(QLatin1String("required by schematic directive on net +3V3")));

    // 3. A conforming track passes: 0.30 mm against the 0.30 mm directive.
    {
        OpenTx tx(doc);
        doc.removeEntity(doc.drawOrder().front());
        addTrack(doc, QStringLiteral("+3V3"), 0.30);
    }
    const pcb::DrcReport fitting = pcb::runDrc(doc, classes, lib);
    CHECK(fitting.widthViolations == 0);
    CHECK(fitting.widthFromSchema == 1);
}

TEST_CASE("M5c: a schematic directive and a board rule that disagree produce a NAMED conflict",
          "[pcb][constraints]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, QStringLiteral("+3V3"), 0.15);
    }
    pcb::NetClassSet classes;

    // The card's case: schematic 0.30 mm against a 0.20 mm board rule.
    const pcb::RuleLibrary lib = libraryOf(widthRule(QStringLiteral("Width 1"), QStringLiteral("0.20mm")));
    {
        OpenTx tx(doc);
        addDirective(doc, QStringLiteral("width"), QStringLiteral("net"), QStringLiteral("+3V3"),
                     0.30);
    }
    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(doc);
    REQUIRE(sch.size() == 1);
    CHECK(sch.items.front().mm == Catch::Approx(0.30).margin(1e-9));
    CHECK(sch.items.front().rank() == 3);
    CHECK(sch.items.front().text().contains(QLatin1String("net +3V3")));

    const pcb::EffectiveConstraint ec =
        pcb::resolveConstraint(sch, lib, classes, QStringLiteral("width"),
                               netSubject(QStringLiteral("+3V3")));
    CHECK(ec.found);
    CHECK(ec.conflict);
    CHECK(ec.winner == QLatin1String("schema"));
    CHECK(ec.mm == Catch::Approx(0.30).margin(1e-9));
    CHECK(ec.otherMm == Catch::Approx(0.20).margin(1e-9));
    CHECK(ec.origin == pcb::ConstraintOrigin::Schema);
    CHECK(ec.originText.contains(QLatin1String("schematic directive on net +3V3")));
    CHECK(ec.otherOrigin.contains(QLatin1String("pcb rule 'Width 1'")));
    CHECK(ec.otherOrigin.contains(QLatin1String("board-test")));
    CHECK(ec.reason.contains(QLatin1String("more specific")));
    CHECK(ec.schemaRank == 3);
    CHECK(ec.pcbRank == 0); // the rule is board-wide

    const QStringList shown = pcb::effectiveToText(ec);
    const QString joined = shown.join(QLatin1Char('\n'));
    CHECK(joined.contains(QLatin1String("conflict:")));
    CHECK(joined.contains(QLatin1String("winner: schema")));

    // The same disagreement through the DRC: refused at the schematic value.
    const pcb::DrcReport rep = pcb::runDrc(doc, classes, lib);
    CHECK(rep.widthViolations == 1);
    CHECK(rep.constraintConflicts == 1);
    CHECK(rep.violations.front().required == Catch::Approx(0.30).margin(1e-9));

    // ---- the ladder cuts BOTH ways: a net-scoped board rule outranks a
    //      CLASS-wide schematic directive, and the conflict still names both.
    Document doc2;
    {
        OpenTx tx(doc2);
        addTrack(doc2, QStringLiteral("+3V3"), 0.15);
    }
    pcb::NetClassSet classes2;
    pcb::NetClass power;
    power.name = QStringLiteral("Power");
    power.code = 0;
    power.kind = pcb::ClassKind::Net;
    power.members = QStringList{QStringLiteral("+3V3")};
    classes2.classes.push_back(power);

    const pcb::RuleLibrary lib2 =
        libraryOf(widthRule(QStringLiteral("Width +3V3"), QStringLiteral("0.20mm"),
                            QStringLiteral("InNet('+3V3')"), QStringLiteral("All")));
    {
        OpenTx tx(doc2);
        addDirective(doc2, QStringLiteral("width"), QStringLiteral("class"), QStringLiteral("Power"),
                     0.30);
    }
    const pcb::SchConstraintSet sch2 = pcb::harvestSchConstraints(doc2);
    const pcb::EffectiveConstraint ec2 =
        pcb::resolveConstraint(sch2, lib2, classes2, QStringLiteral("width"),
                               netSubject(QStringLiteral("+3V3"), QStringLiteral("Power")));
    CHECK(ec2.found);
    CHECK(ec2.conflict);
    CHECK(ec2.schemaRank == 2);
    CHECK(ec2.pcbRank == 3);
    CHECK(ec2.winner == QLatin1String("pcb"));
    CHECK(ec2.mm == Catch::Approx(0.20).margin(1e-9));
    CHECK(ec2.originText.contains(QLatin1String("pcb rule 'Width +3V3'")));
    CHECK(ec2.otherOrigin.contains(QLatin1String("class Power")));
    CHECK(ec2.reason.contains(QLatin1String("board rule is more specific")));

    const pcb::DrcReport rep2 = pcb::runDrc(doc2, classes2, lib2);
    CHECK(rep2.widthFromSchema == 0); // the board rule won
    CHECK(rep2.violations.front().required == Catch::Approx(0.20).margin(1e-9));
    CHECK_FALSE(rep2.violations.front().fromSchema);
}

TEST_CASE("M5c: two directives of the same specificity that disagree pick nobody", "[pcb][constraints]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, QStringLiteral("+3V3"), 0.15);
        addDirective(doc, QStringLiteral("width"), QStringLiteral("net"), QStringLiteral("+3V3"),
                     0.30);
        addDirective(doc, QStringLiteral("width"), QStringLiteral("net"), QStringLiteral("+3V3"),
                     0.25);
    }
    pcb::NetClassSet classes;
    const pcb::RuleLibrary lib = libraryOf(widthRule(QStringLiteral("Width"), QStringLiteral("0.20mm")));

    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(doc);
    REQUIRE(sch.size() == 2);

    const pcb::EffectiveConstraint ec =
        pcb::resolveConstraint(sch, lib, classes, QStringLiteral("width"),
                               netSubject(QStringLiteral("+3V3")));
    CHECK(ec.conflict);
    CHECK(ec.winner.isEmpty()); // nobody
    CHECK(ec.tied.size() == 2);
    CHECK(ec.reason.contains(QLatin1String("neither is applied")));
    // The board rule keeps applying — that is stated, not silently chosen.
    CHECK(ec.found);
    CHECK(ec.mm == Catch::Approx(0.20).margin(1e-9));
    CHECK(ec.origin == pcb::ConstraintOrigin::PcbRule);
    CHECK(ec.reason.contains(QLatin1String("the board's")));

    const pcb::DrcReport rep = pcb::runDrc(doc, classes, lib);
    CHECK(rep.widthFromSchema == 0);
    CHECK(rep.constraintConflicts == 1);
    CHECK(rep.violations.front().required == Catch::Approx(0.20).margin(1e-9));
    CHECK_FALSE(rep.violations.front().fromSchema);

    // Two directives that AGREE are agreement, not a conflict: 0.30 twice.
    Document doc2;
    {
        OpenTx tx(doc2);
        addTrack(doc2, QStringLiteral("+3V3"), 0.15);
        addDirective(doc2, QStringLiteral("width"), QStringLiteral("net"), QStringLiteral("+3V3"),
                     0.30);
        addDirective(doc2, QStringLiteral("width"), QStringLiteral("net"), QStringLiteral("+3V3"),
                     0.30);
    }
    const pcb::EffectiveConstraint agreed =
        pcb::resolveConstraint(pcb::harvestSchConstraints(doc2), pcb::RuleLibrary(), classes,
                               QStringLiteral("width"), netSubject(QStringLiteral("+3V3")));
    CHECK(agreed.tied.isEmpty());
    CHECK_FALSE(agreed.conflict);
    CHECK(agreed.winner.isEmpty());
    CHECK(agreed.mm == Catch::Approx(0.30).margin(1e-9));
    CHECK(agreed.origin == pcb::ConstraintOrigin::Schema);
}

TEST_CASE("M5c: the directive travels with the .vkd and nothing else carries it",
          "[pcb][constraints]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("project.vkd"));

    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, QStringLiteral("+3V3"), 0.15);
    }
    doc.setPcbDesign(pcb::pcbDesignToJson(pcb::NetClassSet{},
                                          libraryOf(widthRule(QStringLiteral("Width"),
                                                              QStringLiteral("0.20mm")))));
    {
        OpenTx tx(doc);
        addDirective(doc, QStringLiteral("width"), QStringLiteral("net"), QStringLiteral("+3V3"),
                     0.30);
    }
    QString error;
    REQUIRE(NativeStore::save(doc, path, error));
    CHECK(error.isEmpty());

    // Reopening the SAME document is the whole transport: no ECO command ran,
    // and there is no second copy of the constraint anywhere.
    std::unique_ptr<Document> back = NativeStore::load(path, error);
    REQUIRE(back != nullptr);
    CHECK(error.isEmpty());

    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(*back);
    REQUIRE(sch.size() == 1);
    CHECK(sch.items.front().kind == QLatin1String("width"));
    CHECK(sch.items.front().targetKind == QLatin1String("net"));
    CHECK(sch.items.front().target == QLatin1String("+3V3"));
    CHECK(sch.items.front().mm == Catch::Approx(0.30).margin(1e-9));
    CHECK(back->entity(sch.items.front().entity) != nullptr);

    // And the board side of that reopened document sees it.
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::pcbDesignFromJson(back->pcbDesign(), classes, lib);
    const pcb::DrcReport rep = pcb::runDrc(*back, classes, lib);
    CHECK(rep.widthFromSchema == 1);
    CHECK(rep.widthViolations == 1);
}

TEST_CASE("M5c: the command channel states a directive and the Constraint Manager reads it back",
          "[pcb][constraints]")
{
    Rig rig;
    {
        OpenTx tx(rig.doc);
        addTrack(rig.doc, QStringLiteral("+3V3"), 0.15);
    }
    rig.doc.setPcbDesign(pcb::pcbDesignToJson(pcb::NetClassSet{},
                                              libraryOf(widthRule(QStringLiteral("Width 1"),
                                                                  QStringLiteral("0.20mm")))));

    // A directive on the schema side.
    REQUIRE(rig.run(QStringLiteral("SCHCONSTRAINT ADD WIDTH NET +3V3 0.30")));
    const QString added = rig.log();
    CHECK(added.contains(QLatin1String("SCHCONSTRAINT ADD: width on net +3V3 = 0.3000 mm")));
    CHECK(added.contains(QLatin1String("carried by the document")));
    CHECK(added.contains(QLatin1String("1 directive(s)")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("SCHCONSTRAINT LIST")));
    CHECK(rig.log().contains(QLatin1String("width >= 0.3000 mm on net +3V3")));

    // The PCB-side view: effective value, origin, and the named conflict.
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCONSTRAINT SHOW NET +3V3")));
    const QString shown = rig.log();
    // QStringLiteral, not QLatin1String: the header carries an em dash and a
    // QLatin1String would compare its three UTF-8 bytes as three Latin-1 chars.
    CHECK(shown.contains(QStringLiteral("Constraint Manager — net +3V3")));
    CHECK(shown.contains(QLatin1String("width  0.3000 mm  from schematic directive")));
    CHECK(shown.contains(QLatin1String("conflict:")));
    CHECK(shown.contains(QLatin1String("winner: schema")));
    CHECK(shown.contains(QLatin1String("stated on the schematic: width >= 0.3000 mm")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBCONSTRAINT CONFLICTS")));
    CHECK(rig.log().contains(QLatin1String("1 subject(s) in conflict")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBDRC")));
    const QString drc = rig.log();
    CHECK(drc.contains(QLatin1String("1 of them against a schematic directive")));
    CHECK(drc.contains(QLatin1String("too narrow")));
    CHECK(drc.contains(QLatin1String("required by schematic directive on net +3V3")));

    // REMOVE puts the board rule back in charge, and the conflict goes away.
    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(rig.doc);
    REQUIRE(sch.size() == 1);
    rig.clear();
    REQUIRE(rig.run(QStringLiteral("SCHCONSTRAINT REMOVE %1").arg(sch.items.front().entity)));
    CHECK(rig.log().contains(QLatin1String("0 directive(s) left")));

    rig.clear();
    REQUIRE(rig.run(QStringLiteral("PCBDRC")));
    CHECK(rig.log().contains(QLatin1String("0 violation(s)")));
    CHECK_FALSE(rig.log().contains(QLatin1String("constraint conflict")));

    // An unsupported kind is named, not folded into a number.
    // A cancellation that EXPLAINS itself is not the silent trap of issue #12:
    // the command says why, and the kind is named rather than guessed.
    rig.clear();
    rig.run(QStringLiteral("SCHCONSTRAINT ADD VIA NET +3V3 0.4"));
    CHECK(rig.log().contains(QLatin1String("not a constraint kind")));
    CHECK(pcb::harvestSchConstraints(rig.doc).size() == 0);
}

TEST_CASE("M5c: the constraint kinds this model does not apply are refused or said so",
          "[pcb][constraints]")
{
    CHECK(pcb::constraintKind(QStringLiteral("WIDTH")) == QLatin1String("width"));
    CHECK(pcb::constraintKind(QStringLiteral("Clearance")) == QLatin1String("clearance"));
    CHECK(pcb::constraintKind(QStringLiteral("via")).isEmpty());
    CHECK(pcb::constraintRuleKind(QStringLiteral("width")) == QLatin1String("Width"));
    CHECK(pcb::constraintRuleParam(QStringLiteral("width")) == QLatin1String("MINLIMIT"));
    CHECK(pcb::constraintRuleParam(QStringLiteral("clearance")) == QLatin1String("GAP"));

    // A clearance directive is resolved and reported, but the clearance check is
    // untouched: the DRC of a board with only that directive measures nothing new.
    Document doc;
    {
        OpenTx tx(doc);
        addTrack(doc, QStringLiteral("+3V3"), 0.15);
        addDirective(doc, QStringLiteral("clearance"), QStringLiteral("net"),
                     QStringLiteral("+3V3"), 0.50);
    }
    pcb::NetClassSet classes;
    const pcb::DrcReport rep = pcb::runDrc(doc, classes, pcb::RuleLibrary());
    CHECK(rep.clearanceViolations == 0);
    CHECK(rep.widthFromSchema == 0);

    const pcb::EffectiveConstraint ec =
        pcb::resolveConstraint(pcb::harvestSchConstraints(doc), pcb::RuleLibrary(), classes,
                               QStringLiteral("clearance"), netSubject(QStringLiteral("+3V3")));
    CHECK(ec.found);
    CHECK(ec.origin == pcb::ConstraintOrigin::Schema);
    CHECK(ec.mm == Catch::Approx(0.50).margin(1e-9));
}

TEST_CASE("M5c: a directive placed on an imported .SchDoc leaves that file byte-identical",
          "[pcb][constraints][schdoc]")
{
    const QString src = schRef("S5M0PCBA1.SchDoc");
    if (!QFileInfo::exists(src))
        SKIP("reference schematic not linked: S5M0PCBA1.SchDoc");

    const QByteArray before = sha256(src);
    REQUIRE_FALSE(before.isEmpty());

    SchDocImportResult imp = importSchDoc(src);
    REQUIRE(imp.ok);
    REQUIRE(imp.document != nullptr);
    CHECK(imp.entities > 0);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString vkd = dir.filePath(QStringLiteral("S5M0PCBA1_project.vkd"));

    // The directive is placed through the command channel, on the imported
    // document, and the document is saved as a .vkd — never back into the .SchDoc.
    {
        SelectionSet sel;
        CommandContext ctx(*imp.document, sel);
        CommandProcessor p(ctx);
        registerBuiltinCommands(p);
        CHECK(p.submit(QStringLiteral("SCHCONSTRAINT ADD WIDTH NET +3V3 0.30"), true).ok);
        bool sawEntity = false;
        for (const QString& m : ctx.messages())
            if (m.contains(QLatin1String("as entity")))
                sawEntity = true;
        CHECK(sawEntity);
        QString error;
        REQUIRE(NativeStore::save(*imp.document, vkd, error));
        CHECK(error.isEmpty());
    }

    // The source file was only ever read.
    const QByteArray after = sha256(src);
    CHECK(after == before);
    CHECK(QFileInfo(src).size() > 0);

    // And the directive is in the project document, not in the .SchDoc.
    QString error;
    std::unique_ptr<Document> back = NativeStore::load(vkd, error);
    REQUIRE(back != nullptr);
    const pcb::SchConstraintSet sch = pcb::harvestSchConstraints(*back);
    REQUIRE(sch.size() == 1);
    CHECK(sch.items.front().target == QLatin1String("+3V3"));
    CHECK(sch.items.front().mm == Catch::Approx(0.30).margin(1e-9));
}
