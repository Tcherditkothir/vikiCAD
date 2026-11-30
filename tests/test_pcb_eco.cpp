#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <map>
#include <vector>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/FileOpen.h"
#include "io/NativeStore.h"
#include "pcb/DesignRules.h"
#include "pcb/Connectivity.h"
#include "pcb/Eco.h"
#include "pcb/RuleEdit.h"
#include "pcb/RuleSets.h"

// M11 (PCB-B4) — THE ECO, SCHEMA → PCB.
//
// The practitioner's verdict (2026-11-29, t_9fec9cf5): "the heart is the STATUS
// PER ENTRY plus PARTIAL APPLICATION". Every claim here is built so that it can
// FAIL:
//
//   * THREE CHANGES, THREE ENTRIES — a net the board lacks, a part the schematic
//     dropped, a value the schematic changed: exactly three entries, each with
//     its own readable id (`net.add:SIG`, `comp.rm:C5`, `val.chg:C1`);
//   * THE STABILITY IS THE ID — a second ECODIFF on the same two documents
//     prints the same ids, in the same order, so `ECO APPLY <id>` can be written
//     by hand;
//   * APPLYING ONE CHANGES ONE THING — after `ECO APPLY net.add:SIG` the board
//     gains that net and NOTHING ELSE: every other entity's tags, the design
//     model and the component table are byte-identical, and the two other
//     entries keep their status and their reason;
//   * A REFUSAL NEVER CANCELS THE OTHERS — `ECO APPLY ALL` applies the value
//     change and refuses the part deletion, which stays REFUSED with its reason
//     (its pads sit on a routed net: deleting it would leave copper ending on
//     nothing);
//   * A RENAME IS REFUSED WHEN A RULE IS SCOPED ON THE OLD NAME — renaming would
//     silently re-target a design rule to nothing;
//   * A REMOVAL THAT TEARS NOTHING IS APPLIED — pads, table row and nothing else;
//   * A SCHEMATIC WIDTH DIRECTIVE TRAVELS — `con.add` then a board rule in the
//     set "eco", and after the apply the same diff no longer states it;
//   * ONE TRANSACTION PER ENTRY — one UNDO takes back the entry just applied and
//     leaves the previous one alone.
//
// The reference case (the S5M0 boards) SKIPS when the kits are absent, so it
// never goes red on a machine without them.

using namespace viki;

namespace {

const char* kSchRef = "/home/lex/computer/sch-ref";
const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("test")); }
    ~OpenTx() { doc.commitTransaction(); }
};

EntityId addPad(Document& doc, const QString& ref, const QString& pad, const QString& net,
                const Vec2d& at)
{
    std::vector<PolyVertex> verts{PolyVertex{Vec2d{at.x - 0.4, at.y}, 0.0},
                                  PolyVertex{Vec2d{at.x + 0.4, at.y}, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), false);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    p->setExtraValue(QStringLiteral("pcb.comp"), ref);
    p->setExtraValue(QStringLiteral("pcb.pad"), pad);
    if (!net.isEmpty())
        p->setExtraValue(QStringLiteral("pcb.net"), net);
    p->setExtraValue(QStringLiteral("pcb.layer"), 1);
    return doc.addEntity(std::move(p));
}

EntityId addTrack(Document& doc, const QString& net, const Vec2d& a, const Vec2d& b)
{
    std::vector<PolyVertex> verts{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}};
    auto t = std::make_unique<PolylineEntity>(std::move(verts), false);
    t->setWidth(0.25);
    t->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    t->setExtraValue(QStringLiteral("pcb.net"), net);
    t->setExtraValue(QStringLiteral("pcb.layer"), 1);
    return doc.addEntity(std::move(t));
}

// Components6 as the importer writes it — plus the `value` key a vikiCAD-native
// board can state (the .PcbDoc importer writes PATTERN only, and the ECO says
// so instead of inventing entries).
void setComponentTable(Document& doc,
                       const std::vector<std::tuple<QString, QString, QString>>& rows)
{
    QJsonArray comps;
    for (const auto& [ref, pattern, value] : rows) {
        QJsonObject row{{QStringLiteral("designator"), ref},
                        {QStringLiteral("pattern"), pattern},
                        {QStringLiteral("x"), 0.0},
                        {QStringLiteral("y"), 0.0}};
        if (!value.isEmpty())
            row[QStringLiteral("value")] = value;
        comps.append(row);
    }
    doc.setPcbComponents(QJsonObject{{QStringLiteral("version"), 1},
                                     {QStringLiteral("components"), comps}});
}

EntityId addPin(Document& doc, const Vec2d& body, const Vec2d& tip, const QString& ref,
                const QString& number, const QString& value)
{
    std::vector<PolyVertex> verts{PolyVertex{body, 0.0}, PolyVertex{tip, 0.0}};
    auto pin = std::make_unique<PolylineEntity>(std::move(verts), false);
    pin->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
    pin->setExtraValue(QStringLiteral("sch.tipx"), tip.x);
    pin->setExtraValue(QStringLiteral("sch.tipy"), tip.y);
    pin->setExtraValue(QStringLiteral("sch.comp"), ref);
    pin->setExtraValue(QStringLiteral("sch.pinnumber"), number);
    pin->setExtraValue(QStringLiteral("sch.compvalue"), value);
    return doc.addEntity(std::move(pin));
}

EntityId addWire(Document& doc, const Vec2d& a, const Vec2d& b)
{
    std::vector<PolyVertex> verts{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}};
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), false);
    poly->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("wire"));
    return doc.addEntity(std::move(poly));
}

EntityId addLabel(Document& doc, const QString& text, const Vec2d& at)
{
    auto t = std::make_unique<TextEntity>(at, 1.5, 0.0, text);
    t->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("netlabel"));
    t->setExtraValue(QStringLiteral("sch.connx"), at.x);
    t->setExtraValue(QStringLiteral("sch.conny"), at.y);
    return doc.addEntity(std::move(t));
}

// A directive of the Constraint Manager (M5c): an ordinary text entity whose
// tags the ECO harvests.
EntityId addWidthDirective(Document& doc, const QString& target, double mm, const Vec2d& at)
{
    auto t = std::make_unique<TextEntity>(at, 1.5, 0.0,
                                         QStringLiteral("width %1 mm on %2").arg(mm).arg(target));
    t->setExtraValue(QStringLiteral("sch.constraint"), QStringLiteral("width"));
    t->setExtraValue(QStringLiteral("sch.constraint.target"), QStringLiteral("net"));
    t->setExtraValue(QStringLiteral("sch.constraint.name"), target);
    t->setExtraValue(QStringLiteral("sch.constraint.mm"), mm);
    return doc.addEntity(std::move(t));
}

// The acceptance fixture: a schematic that adds one net, drops one part and
// changes one value, against a board that is routed on GND.
void buildAcceptanceSheet(Document& sheet)
{
    OpenTx tx(sheet);
    addPin(sheet, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("C1"), QStringLiteral("1"),
           QStringLiteral("22k"));
    addPin(sheet, Vec2d{15, 0}, Vec2d{10, 0}, QStringLiteral("C1"), QStringLiteral("2"),
           QStringLiteral("22k"));
    addPin(sheet, Vec2d{-5, 10}, Vec2d{0, 10}, QStringLiteral("R1"), QStringLiteral("1"),
           QStringLiteral("1k"));
    addPin(sheet, Vec2d{15, 10}, Vec2d{10, 10}, QStringLiteral("R1"), QStringLiteral("2"),
           QStringLiteral("1k"));
    addWire(sheet, Vec2d{0, 0}, Vec2d{10, 10});  // SIG: C1.1 – R1.2
    addWire(sheet, Vec2d{10, 0}, Vec2d{0, 10});  // GND: C1.2 – R1.1
    addLabel(sheet, QStringLiteral("SIG"), Vec2d{0, 0});
    addLabel(sheet, QStringLiteral("GND"), Vec2d{10, 0});
}

void buildAcceptanceBoard(Document& board)
{
    OpenTx tx(board);
    addPad(board, QStringLiteral("C1"), QStringLiteral("1"), QString(), Vec2d{0, 0});
    addPad(board, QStringLiteral("C1"), QStringLiteral("2"), QStringLiteral("GND"), Vec2d{10, 0});
    addPad(board, QStringLiteral("R1"), QStringLiteral("1"), QStringLiteral("GND"), Vec2d{0, 10});
    addPad(board, QStringLiteral("R1"), QStringLiteral("2"), QString(), Vec2d{10, 10});
    addPad(board, QStringLiteral("C5"), QStringLiteral("1"), QStringLiteral("GND"), Vec2d{20, 0});
    addPad(board, QStringLiteral("C5"), QStringLiteral("2"), QString(), Vec2d{20, 5});
    addTrack(board, QStringLiteral("GND"), Vec2d{9.5, -1}, Vec2d{0.5, -1});
    setComponentTable(board, {{QStringLiteral("C1"), QStringLiteral("R_0603"), QStringLiteral("10k")},
                              {QStringLiteral("R1"), QStringLiteral("R_0603"), QStringLiteral("1k")},
                              {QStringLiteral("C5"), QStringLiteral("R_0603"), QString()}});
}

// Every (role, component, pad, net) tuple of a document, keyed by EntityId: the
// proof that an apply touched what it said and nothing else.
std::map<qulonglong, QString> tagSnapshot(const Document& doc)
{
    std::map<qulonglong, QString> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& t = e->extra();
        out[qulonglong(id)] = t.value(QStringLiteral("pcb.role")).toString() + QLatin1Char('|')
                              + t.value(QStringLiteral("pcb.comp")).toString() + QLatin1Char('|')
                              + t.value(QStringLiteral("pcb.pad")).toString() + QLatin1Char('|')
                              + t.value(QStringLiteral("pcb.net")).toString();
    }
    return out;
}

QString netOfPad(const Document& doc, const QString& ref, const QString& pad)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& t = e->extra();
        if (t.value(QStringLiteral("pcb.comp")).toString() != ref)
            continue;
        if (t.value(QStringLiteral("pcb.pad")).toString() != pad)
            continue;
        return t.value(QStringLiteral("pcb.net")).toString();
    }
    return QStringLiteral("<no such pad>");
}

QStringList ids(const pcb::EcoDiff& diff)
{
    QStringList out;
    for (const pcb::EcoEntry& e : diff.entries)
        out << e.id;
    return out;
}

} // namespace

// ===================================================================== l'ECO

TEST_CASE("ECO: one net, one part, one value — three entries with their own status",
          "[eco]")
{
    Document sheet;
    buildAcceptanceSheet(sheet);
    Document board;
    buildAcceptanceBoard(board);

    const pcb::EcoDiff diff =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));

    // EXACTLY the three changes the card names. The net divergence on GND (C5's
    // pad leaves the net with the part) is carried by comp.rm:C5, not repeated.
    REQUIRE(diff.entries.size() == 3);
    CHECK(ids(diff).join(QLatin1Char(' '))
          == QStringLiteral("net.add:SIG comp.rm:C5 val.chg:C1"));
    CHECK(diff.countOf(pcb::EcoKind::NetAdded) == 1);
    CHECK(diff.countOf(pcb::EcoKind::ComponentRemoved) == 1);
    CHECK(diff.countOf(pcb::EcoKind::ValueChanged) == 1);
    CHECK(diff.warnings.join(QLatin1Char('\n')).contains(QStringLiteral("not repeated")));

    const pcb::EcoEntry* add = diff.byId(QStringLiteral("net.add:SIG"));
    REQUIRE(add != nullptr);
    CHECK(add->applicable);
    CHECK(add->state == pcb::EcoState::Pending);
    CHECK(add->pads.join(QLatin1Char(' ')) == QStringLiteral("C1.1 R1.2"));
    CHECK(add->action.contains(QStringLiteral("assign net 'SIG'")));

    const pcb::EcoEntry* rm = diff.byId(QStringLiteral("comp.rm:C5"));
    REQUIRE(rm != nullptr);
    CHECK_FALSE(rm->applicable);
    CHECK(rm->reason.contains(QStringLiteral("ROUTED")));
    CHECK(rm->reason.contains(QStringLiteral("GND")));

    const pcb::EcoEntry* val = diff.byId(QStringLiteral("val.chg:C1"));
    REQUIRE(val != nullptr);
    CHECK(val->applicable);
    CHECK(val->action.contains(QStringLiteral("'10k' → '22k'")));

    // THE IDS ARE STABLE: a second diff on the same documents, same order.
    const pcb::EcoDiff again =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    CHECK(ids(again) == ids(diff));
}

TEST_CASE("ECO: applying the net alone leaves every other entity untouched", "[eco]")
{
    Document sheet;
    buildAcceptanceSheet(sheet);
    Document board;
    buildAcceptanceBoard(board);

    pcb::EcoDiff diff =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    const std::map<qulonglong, QString> before = tagSnapshot(board);
    const int entitiesBefore = int(board.drawOrder().size());
    const QByteArray tableBefore =
        QJsonDocument(board.pcbComponents()).toJson(QJsonDocument::Compact);

    pcb::EcoEntry* add = diff.byId(QStringLiteral("net.add:SIG"));
    REQUIRE(add != nullptr);
    QString error;
    REQUIRE(pcb::applyEcoEntry(board, *add, &error));
    CHECK(error.isEmpty());
    CHECK(add->state == pcb::EcoState::Applied);
    CHECK(add->outcome.contains(QStringLiteral("2 pad(s)")));

    // THE BOARD GAINS THE NET...
    CHECK(netOfPad(board, QStringLiteral("C1"), QStringLiteral("1")) == QLatin1String("SIG"));
    CHECK(netOfPad(board, QStringLiteral("R1"), QStringLiteral("2")) == QLatin1String("SIG"));
    // ...AND NOTHING ELSE MOVES.
    CHECK(int(board.drawOrder().size()) == entitiesBefore);
    CHECK(QJsonDocument(board.pcbComponents()).toJson(QJsonDocument::Compact) == tableBefore);
    const std::map<qulonglong, QString> after = tagSnapshot(board);
    REQUIRE(after.size() == before.size());
    int touched = 0;
    for (const auto& kv : before) {
        const auto it = after.find(kv.first);
        REQUIRE(it != after.end());
        if (it->second != kv.second) {
            ++touched;
            // Only the two pads, and only their net.
            CHECK(kv.second.startsWith(QLatin1String("pad|")));
            CHECK(kv.second.section(QLatin1Char('|'), 0, 2)
                  == it->second.section(QLatin1Char('|'), 0, 2));
        }
    }
    CHECK(touched == 2);

    // THE OTHER TWO ENTRIES KEEP THEIR STATUS AND THEIR REASON.
    const pcb::EcoEntry* rm = diff.byId(QStringLiteral("comp.rm:C5"));
    const pcb::EcoEntry* val = diff.byId(QStringLiteral("val.chg:C1"));
    REQUIRE(rm != nullptr);
    REQUIRE(val != nullptr);
    CHECK(rm->state == pcb::EcoState::Pending);
    CHECK(val->state == pcb::EcoState::Pending);
    CHECK_FALSE(rm->reason.isEmpty());

    // ... and the part is still there, untouched.
    CHECK(netOfPad(board, QStringLiteral("C5"), QStringLiteral("1")) == QLatin1String("GND"));
}

TEST_CASE("ECO: APPLY ALL refuses the routed part and applies the value change", "[eco]")
{
    Document sheet;
    buildAcceptanceSheet(sheet);
    Document board;
    buildAcceptanceBoard(board);

    pcb::EcoDiff diff =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    const QString valueBefore = board.pcbComponents()
                                    .value(QStringLiteral("components"))
                                    .toArray()
                                    .at(0)
                                    .toObject()
                                    .value(QStringLiteral("value"))
                                    .toString();
    CHECK(valueBefore == QLatin1String("10k"));

    int applied = 0;
    int refused = 0;
    for (pcb::EcoEntry& e : diff.entries) {
        QString error;
        if (pcb::applyEcoEntry(board, e, &error))
            ++applied;
        else
            ++refused;
    }
    CHECK(applied == 2); // net.add + val.chg
    CHECK(refused == 1); // comp.rm

    // The refusal did NOT cancel the others: the value change landed...
    const QJsonArray rows =
        board.pcbComponents().value(QStringLiteral("components")).toArray();
    CHECK(rows.at(0).toObject().value(QStringLiteral("value")).toString() == QLatin1String("22k"));
    // ...and the refused entry says why, in words, and stays out of the board.
    const pcb::EcoEntry* rm = diff.byId(QStringLiteral("comp.rm:C5"));
    REQUIRE(rm != nullptr);
    CHECK(rm->state == pcb::EcoState::Refused);
    CHECK(rm->outcome.startsWith(QStringLiteral("refused:")));
    CHECK(rm->outcome.contains(QStringLiteral("ROUTED")));
    CHECK(netOfPad(board, QStringLiteral("C5"), QStringLiteral("1")) == QLatin1String("GND"));

    // ONE UNDO takes back the last applied entry and nothing else.
    REQUIRE(board.canUndo());
    board.undo();
    const QJsonArray back = board.pcbComponents().value(QStringLiteral("components")).toArray();
    CHECK(back.at(0).toObject().value(QStringLiteral("value")).toString() == QLatin1String("10k"));
    CHECK(netOfPad(board, QStringLiteral("C1"), QStringLiteral("1")) == QLatin1String("SIG"));
}

TEST_CASE("ECO: a net rename is refused when a design rule is scoped on the old name", "[eco]")
{
    Document sheet;
    {
        OpenTx tx(sheet);
        addPin(sheet, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("A1"), QStringLiteral("1"),
               QStringLiteral("R"));
        addPin(sheet, Vec2d{15, 0}, Vec2d{10, 0}, QStringLiteral("A1"), QStringLiteral("2"),
               QStringLiteral("R"));
        addWire(sheet, Vec2d{0, 0}, Vec2d{10, 0});
        addLabel(sheet, QStringLiteral("NEW"), Vec2d{0, 0});
    }
    Document board;
    {
        OpenTx tx(board);
        addPad(board, QStringLiteral("A1"), QStringLiteral("1"), QStringLiteral("OLD"), Vec2d{0, 0});
        addPad(board, QStringLiteral("A1"), QStringLiteral("2"), QStringLiteral("OLD"), Vec2d{10, 0});
        addTrack(board, QStringLiteral("OLD"), Vec2d{2, 1}, Vec2d{8, 1});
        // A Width rule scoped InNet('OLD') — renaming the net would re-target it.
        pcb::RuleSet set;
        set.name = QStringLiteral("altium-import");
        set.priority = 1;
        set.source = QStringLiteral("test");
        pcb::DesignRule rule;
        rule.kind = QStringLiteral("Width");
        rule.name = QStringLiteral("Width OLD");
        rule.scope1 = QStringLiteral("InNet('OLD')");
        rule.scope2 = QStringLiteral("All");
        rule.params.push_back(pcb::makeRuleParam(QStringLiteral("MINLIMIT"),
                                                 QStringLiteral("0.2mm")));
        set.rules.rules.push_back(rule);
        pcb::RuleLibrary lib;
        QString error;
        REQUIRE(lib.add(set, &error));
        pcb::NetClassSet classes;
        board.setPcbDesign(pcb::pcbDesignToJson(classes, lib));
    }

    pcb::EcoDiff diff =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    const pcb::EcoEntry* ren = diff.byId(QStringLiteral("net.ren:NEW"));
    REQUIRE(ren != nullptr);
    CHECK(ren->kind == pcb::EcoKind::NetRenamed);
    CHECK_FALSE(ren->applicable);
    CHECK(ren->reason.contains(QStringLiteral("Width OLD")));

    // Drop the rule: the same rename becomes applicable and rewrites the copper
    // as well as the pads.
    {
        OpenTx tx(board);
        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        board.setPcbDesign(pcb::pcbDesignToJson(classes, lib));
    }
    pcb::EcoDiff again =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    pcb::EcoEntry* ok = again.byId(QStringLiteral("net.ren:NEW"));
    REQUIRE(ok != nullptr);
    CHECK(ok->applicable);
    QString error;
    REQUIRE(pcb::applyEcoEntry(board, *ok, &error));
    CHECK(netOfPad(board, QStringLiteral("A1"), QStringLiteral("1")) == QLatin1String("NEW"));
    int stillOld = 0;
    for (const pcb::NetNode& n : pcb::buildConnectivity(board).nets)
        if (n.name == QLatin1String("OLD"))
            stillOld += 1;
    CHECK(stillOld == 0);
}

TEST_CASE("ECO: a part with no routed copper is deleted with its table row", "[eco]")
{
    Document sheet;
    {
        OpenTx tx(sheet);
        // One part, one pin, no net: the only difference this board has with the
        // schematic is the part C9 that the sheet no longer names.
        addPin(sheet, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("C1"), QStringLiteral("1"),
               QStringLiteral("1u"));
    }
    Document board;
    {
        OpenTx tx(board);
        addPad(board, QStringLiteral("C1"), QStringLiteral("1"), QString(), Vec2d{0, 0});
        addPad(board, QStringLiteral("C9"), QStringLiteral("1"), QString(), Vec2d{10, 0});
        addPad(board, QStringLiteral("C9"), QStringLiteral("2"), QString(), Vec2d{12, 0});
        setComponentTable(board, {{QStringLiteral("C1"), QStringLiteral("C_0603"), QString()},
                                  {QStringLiteral("C9"), QStringLiteral("C_0603"), QString()}});
    }

    pcb::EcoDiff diff =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    REQUIRE(diff.entries.size() == 1);
    pcb::EcoEntry* rm = diff.byId(QStringLiteral("comp.rm:C9"));
    REQUIRE(rm != nullptr);
    CHECK(rm->applicable);

    const int before = int(board.drawOrder().size());
    QString error;
    REQUIRE(pcb::applyEcoEntry(board, *rm, &error));
    CHECK(int(board.drawOrder().size()) == before - 2);
    CHECK(netOfPad(board, QStringLiteral("C9"), QStringLiteral("1"))
          == QStringLiteral("<no such pad>"));
    const QJsonArray rows = board.pcbComponents().value(QStringLiteral("components")).toArray();
    CHECK(rows.size() == 1);
    CHECK(rows.at(0).toObject().value(QStringLiteral("designator")).toString()
          == QLatin1String("C1"));
}

TEST_CASE("ECO: a width directive on the schematic travels to the board as a rule", "[eco]")
{
    Document sheet;
    {
        OpenTx tx(sheet);
        addPin(sheet, Vec2d{-5, 0}, Vec2d{0, 0}, QStringLiteral("C1"), QStringLiteral("1"),
               QStringLiteral("1u"));
        addWidthDirective(sheet, QStringLiteral("+3V3"), 0.3, Vec2d{0, 20});
    }
    Document board;
    {
        OpenTx tx(board);
        addPad(board, QStringLiteral("C1"), QStringLiteral("1"), QStringLiteral("+3V3"),
               Vec2d{0, 0});
        pcb::RuleSet set;
        set.name = QStringLiteral("altium-import");
        set.source = QStringLiteral("test");
        pcb::DesignRule rule;
        rule.kind = QStringLiteral("Width");
        rule.name = QStringLiteral("Width");
        rule.scope1 = QStringLiteral("All");
        rule.scope2 = QStringLiteral("All");
        rule.params.push_back(pcb::makeRuleParam(QStringLiteral("MINLIMIT"),
                                                 QStringLiteral("0.1mm")));
        set.rules.rules.push_back(rule);
        pcb::RuleLibrary lib;
        QString error;
        REQUIRE(lib.add(set, &error));
        pcb::NetClassSet classes;
        board.setPcbDesign(pcb::pcbDesignToJson(classes, lib));
    }

    pcb::EcoDiff diff =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    // A board-wide rule is not a rule on +3V3: the transfer still adds one.
    const pcb::EcoEntry* con = diff.byId(QStringLiteral("con.add:width/net/+3V3"));
    REQUIRE(con != nullptr);
    CHECK(con->applicable);
    CHECK(con->action.contains(QStringLiteral("MINLIMIT")));

    pcb::EcoEntry* entry = diff.byId(QStringLiteral("con.add:width/net/+3V3"));
    QString error;
    REQUIRE(pcb::applyEcoEntry(board, *entry, &error));

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::pcbDesignFromJson(board.pcbDesign(), classes, lib);
    const pcb::RuleSet* eco = lib.byName(QStringLiteral("eco"));
    REQUIRE(eco != nullptr);
    REQUIRE(eco->rules.size() == 1);
    CHECK(eco->rules.rules[0].kind == QLatin1String("Width"));
    CHECK(eco->rules.rules[0].scope1.contains(QStringLiteral("InNet('+3V3')")));
    REQUIRE(eco->rules.rules[0].param(QStringLiteral("MINLIMIT")) != nullptr);
    CHECK(eco->rules.rules[0].param(QStringLiteral("MINLIMIT"))->mm == Catch::Approx(0.3));

    // The directive now agrees with the board: a second diff has nothing to say
    // about it, which is what makes "apply once" observable.
    const pcb::EcoDiff again =
        pcb::buildEcoDiff(sheet, QStringLiteral("sheet.vkd"), board, QStringLiteral("board.vkd"));
    CHECK(again.byId(QStringLiteral("con.add:width/net/+3V3")) == nullptr);
    CHECK(again.countOf(pcb::EcoKind::ConstraintChanged) == 0);
}

TEST_CASE("ECO: the commands read the diff, apply a subset and keep the refused reason", "[eco][cmd]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    Document sheet;
    buildAcceptanceSheet(sheet);
    Document board;
    buildAcceptanceBoard(board);
    QString error;
    const QString sheetPath = dir.filePath(QStringLiteral("sheet.vkd"));
    const QString boardPath = dir.filePath(QStringLiteral("board.vkd"));
    REQUIRE(NativeStore::save(sheet, sheetPath, error));
    REQUIRE(NativeStore::save(board, boardPath, error));

    SelectionSet selection;
    CommandContext ctx(board, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    // ECODIFF: the ids are printed with their status and what they will do.
    CommandProcessor::Result r = proc.submit(QStringLiteral("ECODIFF ") + sheetPath, true);
    REQUIRE(r.ok);
    QString log;
    for (const QString& m : ctx.messages())
        log += m + QLatin1Char('\n');
    CHECK(log.contains(QStringLiteral("ECO DIFF")));
    CHECK(log.contains(QStringLiteral("3 entrie(s)")));
    CHECK(log.contains(QStringLiteral("net.add:SIG")));
    CHECK(log.contains(QStringLiteral("will assign net 'SIG'")));
    CHECK(log.contains(QStringLiteral("cannot: ")));

    // APPLY the net only.
    ctx.clearMessages();
    r = proc.submit(QStringLiteral("ECO APPLY net.add:SIG"), true);
    REQUIRE(r.ok);
    log.clear();
    for (const QString& m : ctx.messages())
        log += m + QLatin1Char('\n');
    CHECK(log.contains(QStringLiteral("1 applied · 0 refused")));
    CHECK(netOfPad(board, QStringLiteral("C1"), QStringLiteral("1")) == QLatin1String("SIG"));

    // APPLY ALL: the routed part is refused and says why, the value change lands.
    ctx.clearMessages();
    r = proc.submit(QStringLiteral("ECO APPLY ALL"), true);
    REQUIRE(r.ok);
    log.clear();
    for (const QString& m : ctx.messages())
        log += m + QLatin1Char('\n');
    CHECK(log.contains(QStringLiteral("refused comp.rm:C5")));
    CHECK(log.contains(QStringLiteral("ROUTED")));
    CHECK(log.contains(QStringLiteral("1 applied · 1 refused")));

    // ECO reprints the statuses: applied stays applied, refused stays refused.
    ctx.clearMessages();
    r = proc.submit(QStringLiteral("ECO"), true);
    REQUIRE(r.ok);
    log.clear();
    for (const QString& m : ctx.messages())
        log += m + QLatin1Char('\n');
    CHECK(log.contains(QStringLiteral("[applied] net.add:SIG")));
    CHECK(log.contains(QStringLiteral("[refused] comp.rm:C5")));
    CHECK(log.contains(QStringLiteral("[applied] val.chg:C1")));

    // A skipped entry is not applied.
    ctx.clearMessages();
    r = proc.submit(QStringLiteral("ECO SKIP net.add:SIG"), true);
    REQUIRE(r.ok);
    log.clear();
    for (const QString& m : ctx.messages())
        log += m + QLatin1Char('\n');
    CHECK(log.contains(QStringLiteral("already APPLIED")));
}

TEST_CASE("ECO: the S5M0 reference pair gives a named, stable diff", "[eco][ref]")
{
    const QString schPath = QString::fromLatin1(kSchRef) + QStringLiteral("/S5M0PCBA1.SchDoc");
    const QString pcbPath = QString::fromLatin1(kPcbRef) + QStringLiteral("/S5M0PCBA1.PcbDoc");
    if (!QFile::exists(schPath) || !QFile::exists(pcbPath))
        SKIP("the S5M0 reference kits are not on this machine");

    OpenFileResult openedSheet = openFileAny(schPath);
    REQUIRE(openedSheet.ok);
    REQUIRE(openedSheet.document != nullptr);
    OpenFileResult openedBoard = openFileAny(pcbPath);
    REQUIRE(openedBoard.ok);
    REQUIRE(openedBoard.document != nullptr);

    const pcb::EcoDiff diff =
        pcb::buildEcoDiff(*openedSheet.document, QStringLiteral("S5M0PCBA1.SchDoc"),
                          *openedBoard.document, QStringLiteral("S5M0PCBA1.PcbDoc"));
    // THE NUMBERS ARE THE MEASURE, not a shape: the net entries reproduce
    // NETLIST CROSS's counts on this pair (9 added / 5 removed / 22 renamed /
    // 4 changed); the fourth net change (+5V_reg) is carried by the VREG-5V /
    // VREG_5V pair of part entries instead of being repeated, and the component
    // entries are the parts each side draws alone.
    CHECK(diff.countOf(pcb::EcoKind::NetAdded) == 9);
    CHECK(diff.countOf(pcb::EcoKind::NetRemoved) == 5);
    CHECK(diff.countOf(pcb::EcoKind::NetRenamed) == 22);
    CHECK(diff.countOf(pcb::EcoKind::NetChanged) == 3);
    CHECK(diff.countOf(pcb::EcoKind::ComponentAdded) == 1);
    CHECK(diff.countOf(pcb::EcoKind::ComponentRemoved) == 6);
    CHECK(diff.entries.size() == 46);
    CHECK(diff.applicableCount() == 26);

    // Two runs, same ids, in the same order.
    const pcb::EcoDiff again =
        pcb::buildEcoDiff(*openedSheet.document, QStringLiteral("S5M0PCBA1.SchDoc"),
                          *openedBoard.document, QStringLiteral("S5M0PCBA1.PcbDoc"));
    CHECK(ids(again) == ids(diff));
    CHECK_FALSE(ids(diff).isEmpty());

    // Nothing is applied on the reference: it is a read-only measure.
    for (const pcb::EcoEntry& e : diff.entries)
        CHECK(e.state == pcb::EcoState::Pending);
}
