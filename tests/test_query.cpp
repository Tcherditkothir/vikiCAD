#include <catch2/catch_test_macros.hpp>

#include <algorithm>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "pcb/Connectivity.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "query/Mask.h"
#include "query/Query.h"
#include "sch/Netlist.h"

// M4 — the filter language (Altium's PCB/SCH Filter, F12), with a reversible,
// hashable mask. What is proven here, in the order the card asks for it:
//
//   * the PARSER is real: precedence, quoting, arity, and every failure naming
//     the POSITION and the TOKEN — a bare "syntax error" is exactly the thing
//     this card exists to avoid;
//   * every catalogued predicate REACHES the evaluator (a test walks the
//     catalogue, so a predicate can never be a name the engine silently drops);
//   * the ADDRESSED UNIVERSE is the entity table: nets, classes and components
//     are reachable by membership (InNet / InNetClass / BelongsToComponent),
//     never as invented rows;
//   * the MASK is a state: applying it moves the document's visibility digest,
//     lifting it brings the SAME digest back, and a masked object is out of
//     reach of SELECT and ERASE;
//   * on the two real S5M0 boards and the real S5M0 schematic, ten queries are
//     cross-checked against an INDEPENDENT count already produced by the
//     project — pcb::buildConnectivity for the boards (the same numbers NETLIST
//     PCB prints) and sch::buildNetlist for the sheet. Agreement is asserted;
//     disagreement would fail here.
//
// The reference boards live outside the repository; every real-file case SKIPs
// when they are absent.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";
const char* kSchRef = "/home/lex/computer/sch-ref";

QString boardRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

bool haveBoard(const char* board) { return QFileInfo::exists(boardRef(board)); }

QString schRef(const char* file)
{
    return QString::fromLatin1(kSchRef) + QLatin1Char('/') + QLatin1String(file);
}

bool haveSch(const char* file) { return QFileInfo::exists(schRef(file)); }

// ------------------------------------------------------------------ small docs

// Adds an entity inside one transaction (Document requires one) and tags it the
// way the importers do: `pcb.*` on a board, `sch.*` on a sheet.
EntityId addTagged(Document& doc, std::unique_ptr<Entity> e, const QString& roleKey,
                   const QString& role, LayerId layer = 0)
{
    e->setLayerId(layer);
    e->setExtraValue(roleKey, role);
    return doc.addEntity(std::move(e));
}

void tag(Document& doc, EntityId id, const QString& key, const QJsonValue& value)
{
    if (Entity* e = doc.entity(id))
        e->setExtraValue(key, value);
}

std::unique_ptr<Entity> stroke(const std::vector<Vec2d>& pts, bool closed = false)
{
    std::vector<PolyVertex> verts;
    for (const Vec2d& p : pts)
        verts.push_back(PolyVertex{p, 0.0});
    return std::make_unique<PolylineEntity>(std::move(verts), closed);
}

// A board with three nets worth of copper: GND (2 pads, 1 track, 1 via),
// VCC (2 pads), and one designator text that carries pcb.net=GND in the file
// (the importer does write it) but is NOT an object on the net.
struct TinyBoard {
    Document doc;
    LayerId top = 0;
    LayerId bottom = 0;
    EntityId padGnd1 = 0, padGnd2 = 0, padVcc1 = 0, padVcc2 = 0;
    EntityId trackGnd = 0, viaGnd = 0, textGnd = 0;

    TinyBoard()
    {
        top = doc.ensureLayer(QStringLiteral("PCB_Cu_Top"));
        bottom = doc.ensureLayer(QStringLiteral("PCB_Cu_Bottom"));

        pcb::NetClassSet classes;
        pcb::NetClass all;
        all.name = QStringLiteral("All Nets");
        all.code = 0;
        all.kind = pcb::ClassKind::Net;
        all.superClass = true;
        classes.classes.push_back(all);
        pcb::NetClass power;
        power.name = QStringLiteral("Power");
        power.code = 0;
        power.kind = pcb::ClassKind::Net;
        power.members = {QStringLiteral("GND"), QStringLiteral("VCC")};
        classes.classes.push_back(power);
        pcb::DesignRuleSet rules;
        doc.setPcbDesign(pcb::pcbDesignToJson(classes, rules));

        doc.beginTransaction(QStringLiteral("tiny board"));
        padGnd1 = addTagged(doc, std::make_unique<PointEntity>(Vec2d{1, 1}),
                            QStringLiteral("pcb.role"), QStringLiteral("pad"), top);
        padGnd2 = addTagged(doc, std::make_unique<PointEntity>(Vec2d{2, 1}),
                            QStringLiteral("pcb.role"), QStringLiteral("pad"), top);
        padVcc1 = addTagged(doc, std::make_unique<PointEntity>(Vec2d{1, 5}),
                            QStringLiteral("pcb.role"), QStringLiteral("pad"), bottom);
        padVcc2 = addTagged(doc, std::make_unique<PointEntity>(Vec2d{2, 5}),
                            QStringLiteral("pcb.role"), QStringLiteral("pad"), bottom);
        trackGnd = addTagged(doc, stroke({{1, 1}, {5, 1}}),
                             QStringLiteral("pcb.role"), QStringLiteral("track"), top);
        viaGnd = addTagged(doc, std::make_unique<CircleEntity>(Vec2d{5, 1}, 0.3),
                           QStringLiteral("pcb.role"), QStringLiteral("via"), 0);
        textGnd = addTagged(doc, std::make_unique<TextEntity>(Vec2d{1, 8}, 1.0, 0.0,
                                                              QStringLiteral("GND")),
                            QStringLiteral("pcb.role"), QStringLiteral("designator"), top);
        tag(doc, padGnd1, QStringLiteral("pcb.net"), QStringLiteral("GND"));
        tag(doc, padGnd1, QStringLiteral("pcb.comp"), QStringLiteral("U1"));
        tag(doc, padGnd1, QStringLiteral("pcb.pad"), QStringLiteral("1"));
        tag(doc, padGnd2, QStringLiteral("pcb.net"), QStringLiteral("GND"));
        tag(doc, padGnd2, QStringLiteral("pcb.comp"), QStringLiteral("U2"));
        tag(doc, padGnd2, QStringLiteral("pcb.pad"), QStringLiteral("2"));
        tag(doc, padVcc1, QStringLiteral("pcb.net"), QStringLiteral("VCC"));
        tag(doc, padVcc1, QStringLiteral("pcb.comp"), QStringLiteral("U1"));
        tag(doc, padVcc1, QStringLiteral("pcb.pad"), QStringLiteral("3"));
        tag(doc, padVcc2, QStringLiteral("pcb.net"), QStringLiteral("VCC"));
        tag(doc, padVcc2, QStringLiteral("pcb.comp"), QStringLiteral("U3"));
        tag(doc, padVcc2, QStringLiteral("pcb.pad"), QStringLiteral("1"));
        tag(doc, trackGnd, QStringLiteral("pcb.net"), QStringLiteral("GND"));
        tag(doc, trackGnd, QStringLiteral("pcb.layer"), 1);
        tag(doc, viaGnd, QStringLiteral("pcb.net"), QStringLiteral("GND"));
        tag(doc, textGnd, QStringLiteral("pcb.net"), QStringLiteral("GND"));
        tag(doc, textGnd, QStringLiteral("pcb.comp"), QStringLiteral("U1"));
        // The importer tags EVERY board entity with the file's layer number, so
        // OnLayer(name) and OnLayer(<number>) are two spellings of one test.
        for (const EntityId id : {padGnd1, padGnd2, trackGnd, textGnd})
            tag(doc, id, QStringLiteral("pcb.layer"), 1);
        for (const EntityId id : {padVcc1, padVcc2})
            tag(doc, id, QStringLiteral("pcb.layer"), 32);
        doc.commitTransaction();
    }
};

// A sheet with ONE named net: wire (0,0)-(10,0), a net label GND anchored at
// (0,0), and a pin of U1 whose electrical tip lands on the wire's far end.
struct TinySheet {
    Document doc;
    EntityId wire = 0, label = 0, pin = 0, otherWire = 0;

    TinySheet()
    {
        doc.ensureLayer(QStringLiteral("Wires"));
        doc.beginTransaction(QStringLiteral("tiny sheet"));
        wire = addTagged(doc, stroke({{0, 0}, {10, 0}}),
                         QStringLiteral("sch.role"), QStringLiteral("wire"));
        label = addTagged(doc, std::make_unique<TextEntity>(Vec2d{0, 0}, 1.3, 0.0,
                                                            QStringLiteral("GND")),
                          QStringLiteral("sch.role"), QStringLiteral("netlabel"));
        tag(doc, label, QStringLiteral("sch.connx"), 0.0);
        tag(doc, label, QStringLiteral("sch.conny"), 0.0);
        // body end at (12,0), electrical tip at (10,0): the netlist joins a pin
        // at its TIP.
        pin = addTagged(doc, stroke({{12, 0}, {10, 0}}), QStringLiteral("sch.role"),
                        QStringLiteral("pin"));
        tag(doc, pin, QStringLiteral("sch.tipx"), 10.0);
        tag(doc, pin, QStringLiteral("sch.tipy"), 0.0);
        tag(doc, pin, QStringLiteral("sch.comp"), QStringLiteral("U1"));
        tag(doc, pin, QStringLiteral("sch.pinnumber"), QStringLiteral("7"));
        tag(doc, pin, QStringLiteral("sch.pinname"), QStringLiteral("VSS"));
        otherWire = addTagged(doc, stroke({{0, 20}, {10, 20}}),
                              QStringLiteral("sch.role"), QStringLiteral("wire"));
        doc.commitTransaction();
    }
};

query::Result runExpr(const Document& doc, const QString& expr,
                      const std::vector<EntityId>* scope = nullptr)
{
    const query::Parsed parsed = query::parse(expr);
    return query::run(doc, parsed, query::Domain::Auto, scope);
}

std::vector<EntityId> ids(const query::Result& r)
{
    std::vector<EntityId> out;
    for (const query::Match& m : r.matches)
        out.push_back(m.id);
    std::sort(out.begin(), out.end());
    return out;
}

} // namespace

// -------------------------------------------------------------------- parser

TEST_CASE("query: And binds tighter than Or, and parentheses override it", "[query]")
{
    // A: pad. B: track. C: via.  A And B -> 0 objects; A Or B -> 2.
    const TinyBoard b;
    REQUIRE(runExpr(b.doc, QStringLiteral("IsPad And IsTrack")).matches.empty());
    REQUIRE(runExpr(b.doc, QStringLiteral("IsPad Or IsTrack")).matches.size() == 5);
    // (pad and track) or via  ==  via     — 1, not 6
    REQUIRE(runExpr(b.doc, QStringLiteral("IsPad And IsTrack Or IsVia")).matches.size() == 1);
    // pad and (track or via)  ==  0
    REQUIRE(runExpr(b.doc, QStringLiteral("IsPad And (IsTrack Or IsVia)")).matches.empty());
}

TEST_CASE("query: keywords are case-insensitive, quotes both spellings", "[query]")
{
    const TinyBoard b;
    const query::Result a = runExpr(b.doc, QStringLiteral("InNet('GND') and IsPad"));
    const query::Result c = runExpr(b.doc, QStringLiteral("InNet(\"GND\") AND IsPad"));
    REQUIRE(a.matches.size() == 2);
    REQUIRE(ids(a) == ids(c));
    const query::Result notGnd = runExpr(b.doc, QStringLiteral("NOT InNet('GND') AND IsPad"));
    REQUIRE(notGnd.matches.size() == 2); // the two VCC pads
    // A bare word is accepted where a string is expected.
    REQUIRE(runExpr(b.doc, QStringLiteral("InNet(GND)")).matches.size() == 4);
}

TEST_CASE("query: a missing operand names the position and the token", "[query]")
{
    // The card's own example. It must fail, and it must say WHERE and WHAT.
    const query::Parsed p = query::parse(QStringLiteral("InNet('VBAT' And"));
    REQUIRE_FALSE(p.ok());
    REQUIRE(p.error.pos >= 0);
    REQUIRE(p.error.token == QLatin1String("And"));
    const QString text = p.error.toString();
    INFO(text.toStdString());
    REQUIRE(text.startsWith(QLatin1String("syntax error at ")));
    REQUIRE(text.contains(QLatin1String("token: 'And'")));
    // "InNet('VBAT' And" is 16 characters; the offending token starts at 13.
    REQUIRE(p.error.pos == 13);
}

TEST_CASE("query: an unknown predicate names itself, its position and the catalogue", "[query]")
{
    const query::Parsed p = query::parse(QStringLiteral("IsPad And InNewt('GND')"));
    REQUIRE_FALSE(p.ok());
    REQUIRE(p.error.token == QLatin1String("InNewt"));
    REQUIRE(p.error.pos == 10);
    const QString text = p.error.toString();
    INFO(text.toStdString());
    REQUIRE(text.contains(QLatin1String("unknown predicate 'InNewt'")));
    REQUIRE(text.contains(QLatin1String("InNet")));
    REQUIRE(text.contains(QLatin1String("IsPad")));
}

TEST_CASE("query: an unterminated string is reported where it opens", "[query]")
{
    const query::Parsed p = query::parse(QStringLiteral("InNet('GND)"));
    REQUIRE_FALSE(p.ok());
    REQUIRE(p.error.pos == 6);
    REQUIRE(p.error.toString().contains(QLatin1String("unterminated string")));
}

TEST_CASE("query: arity and trailing input are errors, never silent defaults", "[query]")
{
    const query::Parsed none = query::parse(QStringLiteral("InNet"));
    REQUIRE_FALSE(none.ok());
    REQUIRE(none.error.toString().contains(QLatin1String("takes 1 argument(s), got 0")));

    const query::Parsed two = query::parse(QStringLiteral("IsPad('GND')"));
    REQUIRE_FALSE(two.ok());
    REQUIRE(two.error.toString().contains(QLatin1String("takes 0 argument(s), got 1")));

    const query::Parsed trailing = query::parse(QStringLiteral("IsPad IsTrack"));
    REQUIRE_FALSE(trailing.ok());
    REQUIRE(trailing.error.toString().contains(QLatin1String("trailing input")));

    const query::Parsed emptyParens = query::parse(QStringLiteral("()"));
    REQUIRE_FALSE(emptyParens.ok());
    REQUIRE(emptyParens.error.toString().contains(QLatin1String("empty parentheses")));
}

TEST_CASE("query: every catalogued predicate reaches the evaluator", "[query]")
{
    // A predicate in the catalogue with no case in the evaluator would answer a
    // silent 0. Walk the whole catalogue and make sure the engine either
    // ANSWERS it or fails for a named reason (unknown class), never with the
    // "evaluator has no case" sentinel.
    const TinyBoard board;
    const TinySheet sheet;
    for (const query::PredicateInfo& p : query::predicateCatalogue()) {
        QString expr = p.name;
        if (p.name == QLatin1String("InNet")) expr = QStringLiteral("InNet('GND')");
        else if (p.name == QLatin1String("InNetClass")) expr = QStringLiteral("InNetClass('Power')");
        else if (p.name == QLatin1String("BelongsToComponent"))
            expr = QStringLiteral("BelongsToComponent('U1')");
        else if (p.name == QLatin1String("OnLayer")) expr = QStringLiteral("OnLayer('PCB_Cu_Top')");
        else if (p.name == QLatin1String("WithinRect"))
            expr = QStringLiteral("WithinRect(0,0,100,100)");
        else if (p.name == QLatin1String("Like")) expr = QStringLiteral("Like('type','*')");

        if (p.domain == QLatin1String("sch")) {
            const query::Result r = runExpr(sheet.doc, expr);
            INFO(p.name.toStdString() << " on a sheet");
            REQUIRE(r.ok);
        } else {
            const query::Result r = runExpr(board.doc, expr);
            INFO(p.name.toStdString() << " on a board");
            REQUIRE(r.ok);
            INFO(r.error.toString().toStdString());
            REQUIRE_FALSE(r.error.toString().contains(QLatin1String("no case")));
        }
    }
}

// ------------------------------------------------------------------ semantics

TEST_CASE("query: InNet reaches the objects ON a net, not every tag that names it",
          "[query]")
{
    const TinyBoard b;
    // 2 pads + 1 track + 1 via. The designator text carries pcb.net=GND in the
    // file but is not an object on the net — counting it would make InNet
    // disagree with NETLIST PCB for no reason.
    const query::Result onGnd = runExpr(b.doc, QStringLiteral("InNet('GND')"));
    REQUIRE(onGnd.matches.size() == 4);
    REQUIRE(ids(onGnd) == std::vector<EntityId>{b.padGnd1, b.padGnd2, b.trackGnd, b.viaGnd});

    // … and it stays reachable, by property, for the curious.
    const query::Result texts =
        runExpr(b.doc, QStringLiteral("Like('role','designator') And Like('net','GND')"));
    REQUIRE(ids(texts) == std::vector<EntityId>{b.textGnd});
}

TEST_CASE("query: net classes resolve through the S6 model, members and superclass",
          "[query]")
{
    const TinyBoard b;
    REQUIRE(runExpr(b.doc, QStringLiteral("InNetClass('Power')")).matches.size() == 6);
    // The built-in "All Nets" superclass holds every net by definition.
    REQUIRE(runExpr(b.doc, QStringLiteral("InNetClass('all nets')")).matches.size() == 6);
    REQUIRE(runExpr(b.doc, QStringLiteral("InNetClass('Power') And IsTrack")).matches.size() == 1);

    // An unknown class is a broken query, not an empty answer, and the message
    // lists the classes the board actually has.
    const query::Result unknown = runExpr(b.doc, QStringLiteral("InNetClass('Nope')"));
    REQUIRE_FALSE(unknown.ok);
    INFO(unknown.error.toString().toStdString());
    REQUIRE(unknown.error.toString().contains(QLatin1String("no net class 'Nope'")));
    REQUIRE(unknown.error.toString().contains(QLatin1String("All Nets")));
}

TEST_CASE("query: OnLayer takes the layer NAME or the board's own number", "[query]")
{
    const TinyBoard b;
    // 2 pads + the track + the designator text are all on the top copper: a
    // layer test says nothing about nets.
    REQUIRE(runExpr(b.doc, QStringLiteral("OnLayer('PCB_Cu_Top')")).matches.size() == 4);
    // Altium's spelling of the same layer, without the document's prefix.
    REQUIRE(runExpr(b.doc, QStringLiteral("OnLayer('Cu_Top')")).matches.size() == 4);
    // Case is not information.
    REQUIRE(runExpr(b.doc, QStringLiteral("OnLayer('pcb_cu_top')")).matches.size() == 4);
    // The file's own layer index says the same thing.
    REQUIRE(runExpr(b.doc, QStringLiteral("OnLayer(1)")).matches.size() == 4);

    const query::Result nope = runExpr(b.doc, QStringLiteral("OnLayer('Nope')"));
    REQUIRE(nope.ok); // 0 objects, but SAID so
    REQUIRE(nope.matches.empty());
    REQUIRE_FALSE(nope.warnings.isEmpty());
    REQUIRE(nope.warnings.first().contains(QLatin1String("no layer named 'Nope'")));
}

TEST_CASE("query: WithinRect, Like and BelongsToComponent", "[query]")
{
    const TinyBoard b;
    // Only the two GND pads sit at y=1 with x<=2.
    REQUIRE(ids(runExpr(b.doc, QStringLiteral("WithinRect(0,0,3,3)")))
            == std::vector<EntityId>{b.padGnd1, b.padGnd2});
    // A rectangle is direction-agnostic.
    REQUIRE(ids(runExpr(b.doc, QStringLiteral("WithinRect(3,3,0,0)")))
            == std::vector<EntityId>{b.padGnd1, b.padGnd2});

    REQUIRE(ids(runExpr(b.doc, QStringLiteral("Like('pad','1')")))
            == std::vector<EntityId>{b.padGnd1, b.padVcc2});
    // '?' is exactly one character: every U1/U2/U3 object matches.
    REQUIRE(ids(runExpr(b.doc, QStringLiteral("Like('component','u?')")))
            == std::vector<EntityId>{b.padGnd1, b.padGnd2, b.padVcc1, b.padVcc2, b.textGnd});
    REQUIRE(ids(runExpr(b.doc, QStringLiteral("Like('component','U1')")))
            == std::vector<EntityId>{b.padGnd1, b.padVcc1, b.textGnd});

    // A component is reachable as the pads, the pins and its own text.
    REQUIRE(ids(runExpr(b.doc, QStringLiteral("BelongsToComponent('U1')")))
            == std::vector<EntityId>{b.padGnd1, b.padVcc1, b.textGnd});
}

TEST_CASE("query: on a sheet, InNet reaches the wires, the pins and the labels",
          "[query]")
{
    const TinySheet s;
    const sch::Netlist nl = sch::buildNetlist(s.doc);
    REQUIRE(nl.nets.size() == 1);
    REQUIRE(nl.nets.front().name == QLatin1String("GND"));
    REQUIRE(nl.nets.front().pins.size() == 1);
    REQUIRE(nl.nets.front().wires.size() == 1);

    // The three objects that ARE the net: its wire, its label and its pin.
    REQUIRE(ids(runExpr(s.doc, QStringLiteral("InNet('GND')")))
            == std::vector<EntityId>{s.wire, s.label, s.pin});
    REQUIRE(ids(runExpr(s.doc, QStringLiteral("IsWire")))
            == std::vector<EntityId>{s.wire, s.otherWire});
    REQUIRE(ids(runExpr(s.doc, QStringLiteral("IsWire And InNet('GND')")))
            == std::vector<EntityId>{s.wire});
    REQUIRE(ids(runExpr(s.doc, QStringLiteral("IsPin And BelongsToComponent('U1')")))
            == std::vector<EntityId>{s.pin});
    REQUIRE(ids(runExpr(s.doc, QStringLiteral("IsNetLabel")))
            == std::vector<EntityId>{s.label});

    // A near miss is named with the nets that exist, not answered with 0.
    const query::Result miss = runExpr(s.doc, QStringLiteral("InNet('GN')"));
    REQUIRE(miss.ok);
    REQUIRE(miss.matches.empty());
    REQUIRE_FALSE(miss.warnings.isEmpty());
    REQUIRE(miss.warnings.first().contains(QLatin1String("did you mean GND")));
}

TEST_CASE("query: a PCB predicate on a sheet is an error naming both families", "[query]")
{
    const TinySheet s;
    const query::Result r = runExpr(s.doc, QStringLiteral("IsPad"));
    REQUIRE_FALSE(r.ok);
    INFO(r.error.toString().toStdString());
    REQUIRE(r.error.toString().contains(QLatin1String("IsPad")));
    REQUIRE(r.error.toString().contains(QLatin1String("PCB")));
    REQUIRE(r.error.toString().contains(QLatin1String("schematic")));

    const TinyBoard b;
    const query::Result r2 = runExpr(b.doc, QStringLiteral("IsWire"));
    REQUIRE_FALSE(r2.ok);
    REQUIRE(r2.error.toString().contains(QLatin1String("IsWire")));
}

TEST_CASE("query: the result carries the objects, ids and warnings as JSON", "[query]")
{
    const TinyBoard b;
    const query::Result r = runExpr(b.doc, QStringLiteral("InNet('VCC')"));
    const QJsonObject j = query::resultToJson(r);
    REQUIRE(j.value(QStringLiteral("domain")).toString() == QLatin1String("pcb"));
    REQUIRE(j.value(QStringLiteral("count")).toInt() == 2);
    REQUIRE(j.value(QStringLiteral("ids")).toArray().size() == 2);
    const QJsonObject first = j.value(QStringLiteral("objects")).toArray().first().toObject();
    REQUIRE(first.value(QStringLiteral("net")).toString() == QLatin1String("VCC"));
    REQUIRE(first.value(QStringLiteral("layer")).toString().startsWith(QLatin1String("PCB_Cu_")));
    REQUIRE(first.value(QStringLiteral("bounds")).toArray().size() == 4);
}

// ---------------------------------------------------------------------- mask

TEST_CASE("query: the mask is a reversible, hashable state", "[query][mask]")
{
    const TinyBoard b;
    query::MaskState mask;
    const QString before = query::visibilityDigest(b.doc, mask);
    REQUIRE(before.size() == 64);

    const query::Result r = runExpr(b.doc, QStringLiteral("InNet('GND')"));
    std::vector<EntityId> masked;
    for (const query::Match& m : r.matches)
        masked.push_back(m.id);
    mask.set(masked);
    const QString during = query::visibilityDigest(b.doc, mask);
    REQUIRE(during != before);
    REQUIRE(mask.size() == 4);
    REQUIRE(mask.masked(b.padGnd1));
    REQUIRE_FALSE(mask.editable(b.padGnd1));

    mask.clear();
    REQUIRE(query::visibilityDigest(b.doc, mask) == before);

    // Order and duplicates are not state.
    query::MaskState a, c;
    a.set({3, 1, 2});
    c.set({2, 3, 1, 2});
    REQUIRE(a.ids() == c.ids());
    REQUIRE(query::visibilityDigest(b.doc, a) == query::visibilityDigest(b.doc, c));
}

TEST_CASE("query: a mask takes its objects out of editing reach, and lifting it gives them back",
          "[query][mask]")
{
    Document doc;
    doc.ensureLayer(QStringLiteral("0"));
    doc.beginTransaction(QStringLiteral("two points"));
    const EntityId low = addTagged(doc, std::make_unique<PointEntity>(Vec2d{1, 1}),
                                   QStringLiteral("sch.role"), QStringLiteral("wire"));
    const EntityId high = addTagged(doc, std::make_unique<PointEntity>(Vec2d{100, 100}),
                                    QStringLiteral("sch.role"), QStringLiteral("wire"));
    doc.commitTransaction();

    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor proc{ctx};
    registerBuiltinCommands(proc);

    REQUIRE(proc.submit(QStringLiteral("QUERY MASK WithinRect(0,0,10,10)"), true).ok);
    REQUIRE(ctx.mask().size() == 1);
    REQUIRE(ctx.mask().masked(low));
    const QString maskedDigest = query::visibilityDigest(doc, ctx.mask());

    // SELECT cannot reach a masked object and says how many it left out.
    REQUIRE(proc.submit(QStringLiteral("QUERY SELECT IsWire OR Like('type','point')"), true).ok);
    REQUIRE(selection.size() == 1);
    REQUIRE(selection.contains(high));
    bool saidSo = false;
    for (const QString& m : ctx.messages())
        saidSo = saidSo || m.contains(QLatin1String("masked object(s) left out"));
    REQUIRE(saidSo);

    // ERASE cannot either. (A non-empty selection is pickfirst input for ERASE,
    // so the ids must be the only thing on the line.)
    selection.clear();
    ctx.clearMessages();
    REQUIRE(proc.submit(
                QStringLiteral("ERASE %1 %2").arg(low).arg(high), true)
                .ok);
    REQUIRE(doc.entity(high) == nullptr);
    REQUIRE(doc.entity(low) != nullptr);
    bool eraseSaidSo = false;
    for (const QString& m : ctx.messages())
        eraseSaidSo = eraseSaidSo || m.contains(QLatin1String("not erased"));
    REQUIRE(eraseSaidSo);

    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY UNMASK"), true).ok);
    REQUIRE(ctx.mask().isEmpty());
    REQUIRE(query::visibilityDigest(doc, ctx.mask()) != maskedDigest);
}

// ------------------------------------------------------------------ commands

TEST_CASE("query: QUERY lists, selects, and composes through the selection",
          "[query][command]")
{
    TinyBoard b; // mutable: CommandContext needs a Document it may write to
    SelectionSet selection;
    CommandContext ctx{b.doc, selection};
    CommandProcessor proc{ctx};
    registerBuiltinCommands(proc);

    auto countLine = [&]() {
        QString out;
        for (const QString& m : ctx.messages())
            if (m.contains(QLatin1String("object(s) in pcb")))
                out = m;
        return out;
    };

    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY IsPad"), true).ok);
    REQUIRE(countLine() == QLatin1String("4 object(s) in pcb"));

    // SELECT, then filter INSIDE the selection: the composition Altium has.
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY SELECT IsPad"), true).ok);
    REQUIRE(selection.size() == 4);
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY USING SELECTED InNet('GND')"), true).ok);
    REQUIRE(countLine() == QLatin1String("2 object(s) in pcb"));

    // USING without a selection refuses instead of silently querying everything.
    selection.clear();
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY USING SELECTED IsPad"), true).ok);
    bool refused = false;
    for (const QString& m : ctx.messages())
        refused = refused || m.contains(QLatin1String("the selection is empty"));
    REQUIRE(refused);

    // A broken expression never reaches the selection and never enters history.
    REQUIRE(proc.submit(QStringLiteral("QUERY SELECT IsPad"), true).ok);
    REQUIRE(selection.size() == 4);
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY SELECT InNet('VBAT' And"), true).ok);
    REQUIRE(selection.size() == 4); // untouched
    bool namedError = false;
    for (const QString& m : ctx.messages())
        namedError = namedError || (m.contains(QLatin1String("syntax error at "))
                                    && m.contains(QLatin1String("token:")));
    REQUIRE(namedError);
    REQUIRE(ctx.queryState().session.history.size() == 2); // IsPad, USING SELECTED IsPad
}

TEST_CASE("query: favourites stay in the session, SAVE writes them into the .vkd",
          "[query][command][store]")
{
    TinyBoard b;
    SelectionSet selection;
    CommandContext ctx{b.doc, selection};
    CommandProcessor proc{ctx};
    registerBuiltinCommands(proc);

    REQUIRE(proc.submit(QStringLiteral("QUERY InNet('GND')"), true).ok);
    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY FAV ADD gnd-copper"), true).ok);
    bool stored = false;
    for (const QString& m : ctx.messages())
        stored = stored || m.contains(QLatin1String("favourite 'gnd-copper' = InNet('GND')"));
    REQUIRE(stored);

    ctx.clearMessages();
    REQUIRE(proc.submit(QStringLiteral("QUERY SAVE"), true).ok);
    REQUIRE(b.doc.savedQueries().value(QStringLiteral("queries"))
                .toObject()
                .value(QStringLiteral("gnd-copper"))
                .toString() == QLatin1String("InNet('GND')"));

    // Round trip through the container: a colleague opening the .vkd replays it.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("saved.vkd"));
    QString error;
    REQUIRE(NativeStore::save(b.doc, path, error));
    const auto loaded = NativeStore::load(path, error);
    REQUIRE(loaded != nullptr);
    REQUIRE(loaded->savedQueries().value(QStringLiteral("queries"))
                .toObject()
                .value(QStringLiteral("gnd-copper"))
                .toString() == QLatin1String("InNet('GND')"));

    SelectionSet sel2;
    CommandContext ctx2{*loaded, sel2};
    CommandProcessor proc2{ctx2};
    registerBuiltinCommands(proc2);
    REQUIRE(proc2.submit(QStringLiteral("QUERY FAV gnd-copper"), true).ok);
    bool replayed = false;
    for (const QString& m : ctx2.messages())
        replayed = replayed || m.contains(QLatin1String("4 object(s) in pcb"));
    REQUIRE(replayed);
}

// -------------------------------------------------- the real S5M0 data (10 queries)

namespace {

// A board loaded the way the GUI's File>Open does, so the query engine sees the
// same document every other proof in the project was measured on.
std::unique_ptr<Document> loadBoard(const char* board, QString& error)
{
    PcbDocImportResult imp = importPcbDoc(boardRef(board));
    if (!imp.ok) {
        error = imp.error;
        return nullptr;
    }
    return std::move(imp.document);
}

int countOf(const pcb::Connectivity& c, const QString& net, int* pads, int* tracks, int* vias,
            int* regions)
{
    for (const pcb::NetNode& n : c.nets)
        if (n.name == net) {
            if (pads) *pads = int(n.pads.size());
            if (tracks) *tracks = n.tracks;
            if (vias) *vias = n.vias;
            if (regions) *regions = n.regions;
            return n.copper();
        }
    return -1;
}

} // namespace

TEST_CASE("query: ten real queries on S5M0PCBA1, cross-checked against NETLIST PCB",
          "[query][pcb][real]")
{
    if (!haveBoard("S5M0PCBA1")) {
        WARN("reference board S5M0PCBA1.PcbDoc absent — SKIPPED");
        return;
    }
    QString error;
    const auto doc = loadBoard("S5M0PCBA1", error);
    REQUIRE(doc != nullptr);

    // The independent twin: the connectivity NETLIST PCB prints, computed by
    // another code path from the same tags.
    const pcb::Connectivity conn = pcb::buildConnectivity(*doc);
    REQUIRE(conn.nets.size() == 32);
    REQUIRE(conn.pads == 202);

    // 1 — every pad on the board.
    REQUIRE(runExpr(*doc, QStringLiteral("IsPad")).matches.size() == conn.pads);

    // 2 — the pads of the ground rail.
    int gndPads = 0, gndTracks = 0, gndVias = 0, gndRegions = 0;
    const int gndCopper = countOf(conn, QStringLiteral("GND"), &gndPads, &gndTracks, &gndVias,
                                  &gndRegions);
    REQUIRE(gndPads == 47);
    REQUIRE(runExpr(*doc, QStringLiteral("IsPad And InNet('GND')")).matches.size() == gndPads);

    // 3 — the copper of GND: every object on the net that is not a pad. This is
    //     the query-versus-NETLIST identity the card asks for.
    REQUIRE(runExpr(*doc, QStringLiteral("InNet('GND') And Not IsPad")).matches.size()
            == gndCopper);
    REQUIRE(runExpr(*doc, QStringLiteral("InNet('GND')")).matches.size() == gndPads + gndCopper);

    // 4 — the 3V3 rail's tracks.
    int v3Pads = 0, v3Tracks = 0;
    countOf(conn, QStringLiteral("+3V3_reg"), &v3Pads, &v3Tracks, nullptr, nullptr);
    REQUIRE(runExpr(*doc, QStringLiteral("InNet('+3V3_reg') And IsTrack")).matches.size()
            == v3Tracks);

    // 5 — the battery rail's pads.
    int battPads = 0;
    countOf(conn, QStringLiteral("V_batt"), &battPads, nullptr, nullptr, nullptr);
    REQUIRE(runExpr(*doc, QStringLiteral("IsPad And InNet('V_batt')")).matches.size()
            == battPads);

    // 6 — the 5V rail's vias.
    int v5Vias = 0;
    countOf(conn, QStringLiteral("+5V_reg"), nullptr, nullptr, &v5Vias, nullptr);
    REQUIRE(runExpr(*doc, QStringLiteral("InNet('+5V_reg') And IsVia")).matches.size() == v5Vias);

    // 7 — the GND pour's regions.
    REQUIRE(gndRegions == 14);
    REQUIRE(runExpr(*doc, QStringLiteral("IsRegion And InNet('GND')")).matches.size()
            == gndRegions);

    // 8 — the GND vias.
    REQUIRE(runExpr(*doc, QStringLiteral("IsVia And InNet('GND')")).matches.size() == gndVias);

    // 9 — layer by NAME and by the board's own layer number agree.
    const query::Result byName = runExpr(*doc, QStringLiteral("IsPad And OnLayer('PCB_Cu_Top')"));
    const query::Result byNumber = runExpr(*doc, QStringLiteral("IsPad And OnLayer(1)"));
    REQUIRE_FALSE(byName.matches.empty());
    REQUIRE(ids(byName) == ids(byNumber));

    // 10 — a net class of the real board, resolved through S6.
    const query::Result topClass = runExpr(*doc, QStringLiteral("InNetClass('All Nets')"));
    REQUIRE(topClass.ok);
    // "All Nets" is every object that HAS a net: the pads with a net plus the
    // copper — the 44 pads without a net are on no class by definition.
    REQUIRE(topClass.matches.size()
            == size_t(conn.pads - conn.padsWithoutNet + conn.copperObjects));

    // And the mask, on the same real document: the digest comes back identical.
    query::MaskState mask;
    const QString before = query::visibilityDigest(*doc, mask);
    std::vector<EntityId> masked;
    for (const query::Match& m : runExpr(*doc, QStringLiteral("IsPad And InNet('GND')")).matches)
        masked.push_back(m.id);
    mask.set(masked);
    REQUIRE(query::visibilityDigest(*doc, mask) != before);
    mask.clear();
    REQUIRE(query::visibilityDigest(*doc, mask) == before);
}

TEST_CASE("query: the second S5M0 board answers the same questions independently",
          "[query][pcb][real]")
{
    if (!haveBoard("S5M0PCBB1")) {
        WARN("reference board S5M0PCBB1.PcbDoc absent — SKIPPED");
        return;
    }
    QString error;
    const auto doc = loadBoard("S5M0PCBB1", error);
    REQUIRE(doc != nullptr);
    const pcb::Connectivity conn = pcb::buildConnectivity(*doc);
    REQUIRE(conn.nets.size() == 39);
    REQUIRE(conn.pads == 223);

    REQUIRE(runExpr(*doc, QStringLiteral("IsPad")).matches.size() == conn.pads);

    int gndPads = 0, gndVias = 0, gndRegions = 0;
    const int gndCopper = countOf(conn, QStringLiteral("GND"), &gndPads, nullptr, &gndVias,
                                  &gndRegions);
    REQUIRE(runExpr(*doc, QStringLiteral("IsPad And InNet('GND')")).matches.size() == gndPads);
    REQUIRE(runExpr(*doc, QStringLiteral("InNet('GND') And Not IsPad")).matches.size()
            == gndCopper);
    REQUIRE(runExpr(*doc, QStringLiteral("IsVia And InNet('GND')")).matches.size() == gndVias);
    REQUIRE(runExpr(*doc, QStringLiteral("IsRegion And InNet('GND')")).matches.size()
            == gndRegions);

    int v3Pads = 0;
    countOf(conn, QStringLiteral("+3V3_reg"), &v3Pads, nullptr, nullptr, nullptr);
    REQUIRE(runExpr(*doc, QStringLiteral("InNet('+3V3_reg') And IsPad")).matches.size() == v3Pads);
}

TEST_CASE("query: on the real schematic, InNet agrees with the NETLIST net by net",
          "[query][sch][real]")
{
    if (!haveSch("S5M0PCBA1_import.vkd")) {
        WARN("reference schematic S5M0PCBA1_import.vkd absent — SKIPPED");
        return;
    }
    QString error;
    const auto doc = NativeStore::load(schRef("S5M0PCBA1_import.vkd"), error);
    REQUIRE(doc != nullptr);

    const sch::Netlist nl = sch::buildNetlist(*doc);
    REQUIRE(nl.stats.nets == 36);

    // For every named net of the sheet, the query reaches exactly the pins the
    // netlist names — the two paths do not share a line of code.
    int checked = 0;
    for (const sch::NetEntry& net : nl.nets) {
        if (net.kind == QLatin1String("auto"))
            continue; // auto-named nets are the netlist's own naming, not a name a user types
        const query::Result r =
            runExpr(*doc, QStringLiteral("IsPin And InNet('%1')").arg(net.name));
        INFO("net " << net.name.toStdString() << ": netlist " << net.pins.size() << " pins, query "
                    << r.matches.size());
        REQUIRE(r.ok);
        REQUIRE(r.matches.size() == net.pins.size());
        ++checked;
    }
    REQUIRE(checked >= 20);

    // The wires are reachable too — that is what makes a SELECT on a rail useful.
    const query::Result gndWires = runExpr(*doc, QStringLiteral("IsWire And InNet('GND')"));
    REQUIRE_FALSE(gndWires.matches.empty());
    for (const sch::NetEntry& net : nl.nets)
        if (net.name == QLatin1String("GND"))
            REQUIRE(gndWires.matches.size() == net.wires.size());

    // And the pads of the BOARD versus the pins of the SHEET are two different
    // counts of the same rail: reported, never averaged.
    if (haveBoard("S5M0PCBA1")) {
        const auto board = loadBoard("S5M0PCBA1", error);
        REQUIRE(board != nullptr);
        const pcb::Connectivity conn = pcb::buildConnectivity(*board);
        int pads = 0;
        countOf(conn, QStringLiteral("GND"), &pads, nullptr, nullptr, nullptr);
        int pins = 0;
        for (const sch::NetEntry& net : nl.nets)
            if (net.name == QLatin1String("GND"))
                pins = int(net.pins.size());
        INFO("GND: " << pads << " board pads vs " << pins << " schematic pins");
        REQUIRE(pads == 47);
        REQUIRE(pins == 42);
    }
}
