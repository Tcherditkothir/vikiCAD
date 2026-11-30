#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>

#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include <QTemporaryDir>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/CrossSelect.h"
#include "query/Query.h"

// M3 — cross-select between the schematic and the board, and the placement
// commands that hang off it.
//
// Three tiers, kept apart on purpose:
//   * the MODEL (a component is its pads, its anchor is defined, the selection is
//     ordered and hashable) is tested on documents built here, so every rule is
//     isolated and named;
//   * the COMMANDS run through the real CommandProcessor — SELECTPCB /
//     REPOSITION / ARRANGE / CLASSPCB — on a synthetic board whose anchors are
//     known, so "placed in selection order" and "one undo restores the document"
//     are measured, not asserted from the code's own intent;
//   * the REAL S5M0PCBA1 board and sheet, where the claim that can fail is the
//     named gap between the sheet's designators and the board's components
//     (VREG-5V on the sheet, VREG_5V on the board). It SKIPs when Lex's private
//     references are absent.

using namespace viki;
using Catch::Approx;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";
const char* kSchRef = "/home/lex/computer/sch-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

QString schRef(const char* board)
{
    return QString::fromLatin1(kSchRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".SchDoc");
}

bool haveRealFiles(const char* board)
{
    return QFileInfo::exists(pcbRef(board)) && QFileInfo::exists(schRef(board));
}

struct Rig {
    Document& doc;
    SelectionSet selection;
    CommandContext ctx;
    CommandProcessor processor{ctx};

    explicit Rig(Document& d) : doc(d), ctx(d, selection) { registerBuiltinCommands(processor); }

    bool submit(const QString& line) { return processor.submit(line, true).ok; }

    QStringList run(const QString& line)
    {
        ctx.clearMessages();
        const CommandProcessor::Result r = processor.submit(line, true);
        REQUIRE(r.ok);
        return messages();
    }

    QStringList messages() const
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out;
    }

    bool anyMessageHas(const QString& needle) const
    {
        for (const QString& m : ctx.messages()) {
            if (m.contains(needle))
                return true;
        }
        return false;
    }
};

// ------------------------------------------------------------ synthetic board

struct PadSpec {
    QString comp;
    QString pad;
    QString net;
    Vec2d at;
};

EntityId addPad(Document& doc, const PadSpec& p)
{
    auto c = std::make_unique<CircleEntity>(p.at, 0.25);
    c->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    c->setExtraValue(QStringLiteral("pcb.comp"), p.comp);
    c->setExtraValue(QStringLiteral("pcb.pad"), p.pad);
    c->setExtraValue(QStringLiteral("pcb.net"), p.net);
    return doc.addEntity(std::move(c));
}

void addDesignator(Document& doc, const QString& comp, const Vec2d& at)
{
    auto t = std::make_unique<TextEntity>(at, 1.0, 0.0, comp);
    t->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("designator"));
    t->setExtraValue(QStringLiteral("pcb.comp"), comp);
    doc.addEntity(std::move(t));
}

// C1 has two pads ((0,0) and (2,0) → anchor (1,0)); C2 one at (10,0); C3 one at
// (20,0). The pad BOUNDS are what the anchor is defined on, so the numbers are
// checkable by hand.
void buildBoard(Document& doc)
{
    doc.beginTransaction(QStringLiteral("board fixture"));
    addPad(doc, {QStringLiteral("C1"), QStringLiteral("1"), QStringLiteral("GND"), Vec2d{0.0, 0.0}});
    addPad(doc, {QStringLiteral("C1"), QStringLiteral("2"), QStringLiteral("VCC"), Vec2d{2.0, 0.0}});
    addDesignator(doc, QStringLiteral("C1"), Vec2d{1.0, -1.0});
    addPad(doc, {QStringLiteral("C2"), QStringLiteral("1"), QStringLiteral("GND"), Vec2d{10.0, 0.0}});
    addDesignator(doc, QStringLiteral("C2"), Vec2d{10.0, -1.0});
    addPad(doc, {QStringLiteral("C3"), QStringLiteral("1"), QStringLiteral("SIG"), Vec2d{20.0, 0.0}});
    addDesignator(doc, QStringLiteral("C3"), Vec2d{20.0, -1.0});
    doc.commitTransaction();
}

// A schematic sheet written to disk the way a real one would be read: pins
// carrying `sch.comp`, drawn in the order C3, C1, C2, C99. C99 is named by the
// sheet and deliberately absent from the board, so the gap has to be reported.
bool writeSheet(const QString& path)
{
    Document sch;
    sch.beginTransaction(QStringLiteral("sheet fixture"));
    const auto pin = [&sch](const QString& comp, const Vec2d& at) {
        auto c = std::make_unique<CircleEntity>(at, 0.2);
        c->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
        c->setExtraValue(QStringLiteral("sch.comp"), comp);
        sch.addEntity(std::move(c));
    };
    pin(QStringLiteral("C3"), Vec2d{0.0, 0.0});
    pin(QStringLiteral("C1"), Vec2d{5.0, 0.0});
    pin(QStringLiteral("C2"), Vec2d{10.0, 0.0});
    pin(QStringLiteral("C99"), Vec2d{15.0, 0.0});
    sch.commitTransaction();
    QString error;
    return NativeStore::save(sch, path, error);
}

} // namespace

TEST_CASE("board components are their pads and anchor at the pad-bounds centre", "[crossselect]")
{
    Document doc;
    buildBoard(doc);
    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(doc);
    REQUIRE(comps.size() == 3);

    const pcb::BoardComponent* c1 = pcb::findComponent(comps, QStringLiteral("C1"));
    REQUIRE(c1 != nullptr);
    CHECK(c1->pads == 2);
    CHECK(c1->entities.size() == 3); // two pads + the designator text
    CHECK(c1->anchor.x == Approx(1.0));
    CHECK(c1->anchor.y == Approx(0.0));
    CHECK(c1->nets.join(QLatin1Char(',')) == QStringLiteral("GND,VCC"));

    const pcb::BoardComponent* c2 = pcb::findComponent(comps, QStringLiteral("C2"));
    REQUIRE(c2 != nullptr);
    CHECK(c2->anchor.x == Approx(10.0));

    // Sorted by designator, and a document with no pcb.comp tag has no component.
    CHECK(comps.front().ref == QStringLiteral("C1"));
    CHECK(pcb::boardComponents(Document{}).empty());
}

TEST_CASE("the cross-selection keeps order, de-duplicates and hashes the order", "[crossselect]")
{
    pcb::CrossSelection sel;
    CHECK(sel.empty());
    CHECK(sel.digest().isEmpty());

    sel.set({QStringLiteral("C3"), QStringLiteral("C1"), QStringLiteral("C2"),
             QStringLiteral("C3")});
    REQUIRE(sel.size() == 3);
    CHECK(sel.refs().join(QLatin1Char(' ')) == QStringLiteral("C3 C1 C2"));
    CHECK(sel.sortedRefs().join(QLatin1Char(' ')) == QStringLiteral("C1 C2 C3"));
    CHECK(sel.digest().size() == 64);

    // Order is part of the state: the same members in another order place
    // differently, so they must not hash alike.
    const QString ordered = sel.digest();
    pcb::CrossSelection other;
    other.set({QStringLiteral("C1"), QStringLiteral("C2"), QStringLiteral("C3")});
    CHECK(other.digest() != ordered);
    CHECK(other.sortedRefs() == sel.sortedRefs());

    pcb::CrossSelection again;
    again.set(sel.refs());
    CHECK(again.digest() == ordered);

    sel.clear();
    CHECK(sel.empty());
}

TEST_CASE("SELECTPCB builds the ordered selection from a sheet query and names the gap",
          "[crossselect]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString sheet = dir.filePath(QStringLiteral("sheet.vkd"));
    REQUIRE(writeSheet(sheet));

    Document doc;
    buildBoard(doc);
    Rig rig(doc);
    const QStringList out =
        rig.run(QStringLiteral("SELECTPCB %1 WHERE IsPin").arg(sheet));
    const QString report = out.join(QLatin1Char('\n'));

    // The sheet's order is the selection's order — not the file order of the board.
    CHECK(rig.ctx.crossSelection().refs().join(QLatin1Char(' '))
          == QStringLiteral("C3 C1 C2"));
    CHECK(rig.ctx.crossSelection().size() == 3);
    CHECK(rig.ctx.crossSelection().digest().size() == 64);

    // The board-side entity ids are mirrored into the ordinary selection, so the
    // canvas highlights exactly what the cross-selection names: C3 (pad +
    // designator = 2) + C1 (two pads + designator = 3) + C2 (2) = 7 entities.
    CHECK(rig.ctx.selection().size() == 7);

    // The gap is NAMED, one side at a time.
    CHECK(report.contains(QStringLiteral("named by the sheet (4, sorted): C1 C2 C3 C99")));
    CHECK(report.contains(QStringLiteral("on the board      (3, sorted): C1 C2 C3")));
    CHECK(report.contains(
        QStringLiteral("named by the sheet, absent from the board (1): C99")));

    // Without an argument the command reports the state itself (the CLI/IPC
    // surface): order, set, digest.
    const QStringList state = rig.run(QStringLiteral("SELECTPCB"));
    const QString stateText = state.join(QLatin1Char('\n'));
    CHECK(stateText.contains(QStringLiteral("cross-selection: 3 component(s), digest ")));
    CHECK(stateText.contains(QStringLiteral("in selection order: C3 C1 C2")));
    CHECK(stateText.contains(QStringLiteral("as a set (sorted):  C1 C2 C3")));
}

TEST_CASE("REPOSITION places in selection order and one undo restores the document",
          "[crossselect]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString sheet = dir.filePath(QStringLiteral("sheet.vkd"));
    REQUIRE(writeSheet(sheet));

    Document doc;
    buildBoard(doc);
    Rig rig(doc);
    REQUIRE(rig.submit(QStringLiteral("SELECTPCB %1 WHERE IsPin").arg(sheet)));
    const QString before = queryjson::documentDigest(doc);

    const QStringList out =
        rig.run(QStringLiteral("REPOSITION 20,20 40,20 60,20"));
    const QString report = out.join(QLatin1Char('\n'));
    CHECK(report.contains(QStringLiteral("placement order: C3 C1 C2")));

    // MEASURED from the document: the i-th selected component is at the i-th
    // target. Swapping the order would move C1 to (20,20) and the first check
    // would fail.
    const std::vector<pcb::BoardComponent> after = pcb::boardComponents(doc);
    const pcb::BoardComponent* c3 = pcb::findComponent(after, QStringLiteral("C3"));
    const pcb::BoardComponent* c1 = pcb::findComponent(after, QStringLiteral("C1"));
    const pcb::BoardComponent* c2 = pcb::findComponent(after, QStringLiteral("C2"));
    REQUIRE(c3);
    REQUIRE(c1);
    REQUIRE(c2);
    CHECK(c3->anchor.x == Approx(20.0));
    CHECK(c3->anchor.y == Approx(20.0));
    CHECK(c1->anchor.x == Approx(40.0));
    CHECK(c2->anchor.x == Approx(60.0));

    // One transaction, so a single undo puts every entity back: the document's
    // identity hash is the proof, not a claim.
    CHECK(queryjson::documentDigest(doc) != before);
    REQUIRE(rig.submit(QStringLiteral("UNDO")));
    CHECK(queryjson::documentDigest(doc) == before);
    const std::vector<pcb::BoardComponent> restored = pcb::boardComponents(doc);
    const pcb::BoardComponent* c1b = pcb::findComponent(restored, QStringLiteral("C1"));
    REQUIRE(c1b);
    CHECK(c1b->anchor.x == Approx(1.0));
}

TEST_CASE("REPOSITION refuses a wrong count and a masked component instead of placing",
          "[crossselect]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString sheet = dir.filePath(QStringLiteral("sheet.vkd"));
    REQUIRE(writeSheet(sheet));

    Document doc;
    buildBoard(doc);
    Rig rig(doc);
    REQUIRE(rig.submit(QStringLiteral("SELECTPCB %1 WHERE IsPin").arg(sheet)));
    const QString before = queryjson::documentDigest(doc);

    // Two points for three components: refused by name, nothing moved. (A
    // refusal that EXPLAINS itself is not a headless error — issue #12 only makes
    // a SILENT cancellation an error — so the proof is the message plus the
    // unchanged document, not the submit() flag.)
    rig.ctx.clearMessages();
    rig.submit(QStringLiteral("REPOSITION 10,10 20,10"));
    CHECK(rig.anyMessageHas(QStringLiteral("3 component(s) selected, 2 point(s) given")));
    CHECK(queryjson::documentDigest(doc) == before);

    // A masked object is out of editing reach (M4): the component it belongs to
    // is named and the whole placement is refused.
    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(doc);
    const pcb::BoardComponent* c2 = pcb::findComponent(comps, QStringLiteral("C2"));
    REQUIRE(c2);
    REQUIRE(!c2->entities.empty());
    const EntityId maskedPad = c2->entities.front();
    rig.ctx.mask().set({maskedPad});
    CHECK_FALSE(rig.ctx.mask().editable(maskedPad));
    rig.ctx.clearMessages();
    rig.submit(QStringLiteral("REPOSITION 10,10 20,10 30,10"));
    CHECK(rig.anyMessageHas(QStringLiteral("masked and therefore non-editable: C2")));
    CHECK(queryjson::documentDigest(doc) == before);
    rig.ctx.mask().clear();
}

TEST_CASE("ARRANGE keeps every final centre inside the rectangle, distances documented",
          "[crossselect]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString sheet = dir.filePath(QStringLiteral("sheet.vkd"));
    REQUIRE(writeSheet(sheet));

    Document doc;
    buildBoard(doc);
    Rig rig(doc);
    REQUIRE(rig.submit(QStringLiteral("SELECTPCB %1 WHERE IsPin").arg(sheet)));

    const QStringList out = rig.run(QStringLiteral("ARRANGE 0,0 30,30"));
    const QString report = out.join(QLatin1Char('\n'));
    // 3 components → 2 columns x 2 rows, row-major from the top-left.
    CHECK(report.contains(QStringLiteral("2 column(s) x 2 row(s)")));
    CHECK(report.contains(QStringLiteral("distances along the selection order")));
    CHECK(report.contains(QStringLiteral("smallest / largest centre distance")));

    const std::vector<pcb::BoardComponent> after = pcb::boardComponents(doc);
    const pcb::BoardComponent* c3 = pcb::findComponent(after, QStringLiteral("C3"));  // 1st
    const pcb::BoardComponent* c1 = pcb::findComponent(after, QStringLiteral("C1"));  // 2nd
    const pcb::BoardComponent* c2 = pcb::findComponent(after, QStringLiteral("C2"));  // 3rd
    REQUIRE(c3);
    REQUIRE(c1);
    REQUIRE(c2);
    CHECK(c3->anchor.x == Approx(7.5));
    CHECK(c3->anchor.y == Approx(22.5));
    CHECK(c1->anchor.x == Approx(22.5));
    CHECK(c1->anchor.y == Approx(22.5));
    CHECK(c2->anchor.x == Approx(7.5));
    CHECK(c2->anchor.y == Approx(7.5));

    for (const pcb::BoardComponent* c : {c3, c1, c2}) {
        CHECK(c->anchor.x >= 0.0);
        CHECK(c->anchor.x <= 30.0);
        CHECK(c->anchor.y >= 0.0);
        CHECK(c->anchor.y <= 30.0);
    }
    // Consecutive distance in selection order, measured: 15.0 then sqrt(450).
    CHECK(c3->anchor.distanceTo(c1->anchor) == Approx(15.0));
    CHECK(c1->anchor.distanceTo(c2->anchor) == Approx(21.2132).margin(1e-3));
}

TEST_CASE("CLASSPCB members are exactly the nets of the selection", "[crossselect]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString sheet = dir.filePath(QStringLiteral("sheet.vkd"));
    REQUIRE(writeSheet(sheet));

    Document doc;
    buildBoard(doc);
    Rig rig(doc);
    REQUIRE(rig.submit(QStringLiteral("SELECTPCB %1 WHERE IsPin").arg(sheet)));
    const QStringList out = rig.run(QStringLiteral("CLASSPCB SEL"));
    const QString report = out.join(QLatin1Char('\n'));
    CHECK(report.contains(QStringLiteral("CLASSPCB 'SEL' — 3 net member(s) from 3 component(s)")));

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib);
    const pcb::NetClass* cls = classes.byName(QStringLiteral("SEL"));
    REQUIRE(cls != nullptr);
    CHECK(cls->kind == pcb::ClassKind::Net);
    // C1's two pads (GND, VCC), C2's pad (GND), C3's pad (SIG): exactly three, once
    // each, sorted.
    CHECK(cls->members.join(QLatin1Char(' ')) == QStringLiteral("GND SIG VCC"));
    // The built-in superclass is not invented when the document had no model.
    CHECK(classes.size() == 1);

    // A second run replaces the members instead of adding a duplicate class.
    REQUIRE(rig.submit(QStringLiteral("CLASSPCB SEL")));
    pcb::NetClassSet again;
    pcb::RuleLibrary lib2;
    pcb::pcbDesignFromJson(doc.pcbDesign(), again, lib2);
    CHECK(again.size() == 1);
    CHECK(again.byName(QStringLiteral("SEL"))->members.join(QLatin1Char(' '))
          == QStringLiteral("GND SIG VCC"));

    // A component class of the same name is a collision this command refuses to
    // paper over.
    pcb::NetClass compClass;
    compClass.name = QStringLiteral("C1");
    compClass.code = pcb::classKindCode(pcb::ClassKind::Component);
    compClass.kind = pcb::ClassKind::Component;
    compClass.members = {QStringLiteral("C1")};
    again.classes.push_back(compClass);
    doc.setPcbDesign(pcb::pcbDesignToJson(again, lib2));
    rig.ctx.clearMessages();
    rig.submit(QStringLiteral("CLASSPCB C1"));
    CHECK(rig.anyMessageHas(QStringLiteral("a component class named 'C1' already exists")));
    // And it did not create a second class of that name.
    pcb::NetClassSet afterCollision;
    pcb::RuleLibrary lib3;
    pcb::pcbDesignFromJson(doc.pcbDesign(), afterCollision, lib3);
    CHECK(afterCollision.size() == 2);
    CHECK(afterCollision.byName(QStringLiteral("C1"))->kind == pcb::ClassKind::Component);
}

TEST_CASE("S5M0PCBA1: the sheet's GND pins reach the board's footprints, gap named",
          "[crossselect][pcb]")
{
    if (!haveRealFiles("S5M0PCBA1"))
        SKIP("real board/schematic references not present on this machine");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    REQUIRE(imp.document);
    Rig rig(*imp.document);

    const QStringList out = rig.run(QStringLiteral("SELECTPCB %1 WHERE IsPin And InNet('GND')")
                                        .arg(schRef("S5M0PCBA1")));
    const QString report = out.join(QLatin1Char('\n'));

    // 42 pins on GND name 29 designators; 28 of them exist on the board. The
    // ninth-of-a-kind that does not is VREG-5V: the sheet writes a hyphen where
    // the board writes an underscore (VREG_5V). That is the gap, by name.
    CHECK(rig.ctx.crossSelection().size() == 28);
    CHECK(report.contains(QStringLiteral("named by the sheet, absent from the board (1): VREG-5V")));
    CHECK(report.contains(QStringLiteral("on the board      (28, sorted): C1 C101")));
    for (const QString& ref : rig.ctx.crossSelection().refs())
        CHECK(pcb::findComponent(pcb::boardComponents(*imp.document), ref) != nullptr);

    // A component is the WHOLE set of entities tagged pcb.comp (M3), and since
    // this importer now reads Texts6, that set includes the part's silkscreen —
    // its designator AND its comment. A part taken from the sheet takes its silk
    // with it instead of leaving it behind. 151 copper/pad entities + 58 texts
    // (29 designators + 29 comments; C118 exists twice on this board).
    std::size_t selectedTexts = 0;
    for (const EntityId id : rig.ctx.selection().ids()) {
        const Entity* e = imp.document->entity(id);
        REQUIRE(e != nullptr);
        if (QLatin1String(e->typeName()) != QLatin1String("text"))
            continue;
        ++selectedTexts;
        CHECK(rig.ctx.crossSelection().refs().contains(
            e->extra().value(QStringLiteral("pcb.comp")).toString()));
    }
    CHECK(selectedTexts == 58);
    CHECK(rig.ctx.selection().size() == 151 + selectedTexts);

    // And the placement proof on the real geometry: three parts taken in the
    // order C3, C1, C2 land on the three targets in that order.
    REQUIRE(rig.submit(QStringLiteral("SELECTPCB %1 REFS C3 C1 C2").arg(schRef("S5M0PCBA1"))));
    const std::vector<pcb::BoardComponent> before = pcb::boardComponents(*imp.document);
    const pcb::BoardComponent* b3 = pcb::findComponent(before, QStringLiteral("C3"));
    const pcb::BoardComponent* b1 = pcb::findComponent(before, QStringLiteral("C1"));
    const pcb::BoardComponent* b2 = pcb::findComponent(before, QStringLiteral("C2"));
    REQUIRE(b3);
    REQUIRE(b1);
    REQUIRE(b2);
    const Vec2d a3 = b3->anchor;
    const Vec2d a1 = b1->anchor;
    const Vec2d a2 = b2->anchor;

    CHECK(rig.submit(QStringLiteral("REPOSITION 20,20 40,20 60,20")));
    const std::vector<pcb::BoardComponent> after = pcb::boardComponents(*imp.document);
    const pcb::BoardComponent* n3 = pcb::findComponent(after, QStringLiteral("C3"));
    const pcb::BoardComponent* n1 = pcb::findComponent(after, QStringLiteral("C1"));
    const pcb::BoardComponent* n2 = pcb::findComponent(after, QStringLiteral("C2"));
    REQUIRE(n3);
    REQUIRE(n1);
    REQUIRE(n2);
    CHECK(n3->anchor.x == Approx(20.0));
    CHECK(n1->anchor.x == Approx(40.0));
    CHECK(n2->anchor.x == Approx(60.0));
    // The three parts really did start somewhere else, otherwise the check above
    // would pass by accident.
    CHECK((std::abs(a3.x - 20.0) > 1.0 || std::abs(a3.y - 20.0) > 1.0));
    CHECK((std::abs(a1.x - 40.0) > 1.0 || std::abs(a1.y - 20.0) > 1.0));
    CHECK((std::abs(a2.x - 60.0) > 1.0 || std::abs(a2.y - 20.0) > 1.0));
}
