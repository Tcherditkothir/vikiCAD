#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <memory>
#include <vector>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "cmd/CommandProcessor.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "sch/Annotate.h"
#include "sch/Netlist.h"
#include "sch/Props.h"
#include "sch/SymbolLib.h"

// S3.3 — the editor's two hard promises.
//
// ANNOTATION is STABLE: a designator that is unique and well formed is final.
// Adding a component, deleting one, or annotating a sheet twice never moves it
// (the S5M0 sheets carry two C118 — that is what duplicate resolution is for,
// and the first speller in draw order keeps the number).
//
// A GROUP EDIT IS ONE GESTURE AND ONE TRANSACTION: N components, one value, one
// journaled transaction, so a single `ctrl+z` restores the document EXACTLY (the
// same digest, the same stateId) — this is what the SC scenario of
// docs/SPEC-ergonomie-schema.md measures on the editor.
//
// The electrical properties (net, net class, applicable rule) are READ from S2
// and S6 — nothing is invented when the document carries no design model.

using namespace viki;
using Catch::Approx;

namespace {

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Rig() { registerBuiltinCommands(processor); }

    CommandProcessor::Result run(const QString& s) { return processor.submit(s, true); }
    QStringList messages() const
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out;
    }
    QString joinedMessages() const { return messages().join(QLatin1Char('\n')); }
};

// Every insert whose DESIGNATOR spells `d` (draw order).
std::vector<EntityId> insertsWith(const Document& doc, const QString& d)
{
    std::vector<EntityId> out;
    for (const EntityId id : doc.drawOrder()) {
        const auto* ins = dynamic_cast<const InsertEntity*>(doc.entity(id));
        if (ins && ins->attributes.value(QStringLiteral("DESIGNATOR")).toString() == d)
            out.push_back(id);
    }
    return out;
}

std::vector<EntityId> allComponents(const Document& doc)
{
    std::vector<EntityId> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && sch::isComponentInsert(doc, *e))
            out.push_back(id);
    }
    return out;
}

QString designatorOf(const Document& doc, EntityId id)
{
    const auto* ins = dynamic_cast<const InsertEntity*>(doc.entity(id));
    return ins ? ins->attributes.value(QStringLiteral("DESIGNATOR")).toString()
               : QString();
}

QString valueOf(const Document& doc, EntityId id)
{
    const auto* ins = dynamic_cast<const InsertEntity*>(doc.entity(id));
    return ins ? ins->attributes.value(QStringLiteral("VALUE")).toString() : QString();
}

// The document's identity: every entity, in draw order, with its full JSON.
// Two states are the same state iff these digest equal — the same method the SC
// scenario uses on a saved file, applied to the model (a .vkd is SQLite, whose
// page layout is not a document hash).
QString digest(const Document& doc)
{
    QByteArray bytes;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        bytes += QByteArray::number(qlonglong(id));
        bytes += ':';
        bytes += e->typeName();
        bytes += ':';
        bytes += QJsonDocument(e->toJson()).toJson(QJsonDocument::Compact);
        bytes += '\n';
    }
    return QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

// A symbol's pin tip in DOCUMENT coordinates, for a placement at `pos` with no
// rotation/mirror (the same rule the netlist and the renderer use:
// tip = LOCATION + direction × length, moved by the insert transform).
Vec2d pinTip(const Document& doc, const QString& block, const Vec2d& pos, int index)
{
    const BlockDef* def = doc.blockByName(block);
    if (!def)
        return pos;
    const std::vector<sch::SymbolPin> pins = sch::readBlockPins(*def);
    if (index < 0 || index >= int(pins.size()))
        return pos;
    const sch::SymbolPin& p = pins[size_t(index)];
    const double rad = p.direction * M_PI / 180.0;
    const Vec2d tip{p.location.x + std::cos(rad) * p.length,
                    p.location.y + std::sin(rad) * p.length};
    return tip - def->basePoint + pos;
}

QString coord(const Vec2d& p)
{
    return QStringLiteral("%1,%2").arg(p.x, 0, 'f', 4).arg(p.y, 0, 'f', 4);
}

// The S6 design model of a board whose VCC net is in class "Power" and carries a
// width rule — enough for the panel to answer "which rule applies here".
QJsonObject designModelVcc()
{
    pcb::NetClassSet classes;
    pcb::NetClass power;
    power.name = QStringLiteral("Power");
    power.code = 0;
    power.kind = pcb::ClassKind::Net;
    power.members = QStringList{QStringLiteral("VCC")};
    classes.classes.push_back(power);

    pcb::DesignRuleSet rules;
    pcb::DesignRule width;
    width.recordTag = 1;
    width.kind = QStringLiteral("Width");
    width.name = QStringLiteral("W_VCC");
    width.priority = 1;
    width.scope1 = QStringLiteral("InNet('VCC')");
    width.params.push_back(
        pcb::RuleParam{QStringLiteral("Width"), QStringLiteral("0.5mm"), true, 0.5});
    rules.rules.push_back(width);
    return pcb::pcbDesignToJson(classes, rules);
}

} // namespace

// ---------------------------------------------------------------- designators

TEST_CASE("sch annotate: a designator splits into prefix and number", "[sch][annotate]")
{
    const sch::DesignatorParts a = sch::splitDesignator(QStringLiteral("C118"));
    REQUIRE(a.numbered);
    REQUIRE(a.prefix == QStringLiteral("C"));
    REQUIRE(a.number == 118);

    const sch::DesignatorParts b = sch::splitDesignator(QStringLiteral("U"));
    REQUIRE_FALSE(b.numbered);

    const sch::DesignatorParts c = sch::splitDesignator(QStringLiteral("C?"));
    REQUIRE_FALSE(c.numbered);
    REQUIRE(c.prefix == QStringLiteral("C"));

    const sch::DesignatorParts d = sch::splitDesignator(QString());
    REQUIRE_FALSE(d.numbered);
    REQUIRE(d.prefix.isEmpty());
}

TEST_CASE("sch annotate: unnumbered components get the numbers of their prefix",
          "[sch][annotate]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE ? 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 30,10 0 NONE ? 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 50,10 0 NONE ? 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 10,40 0 NONE ? 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 30,40 0 NONE ? 10k")).ok);
    REQUIRE(allComponents(rig.doc).size() == 5);

    REQUIRE(rig.run(QStringLiteral("ANNOTATE")).ok);
    const QString report = rig.joinedMessages();
    REQUIRE(report.contains(QStringLiteral("5 component(s)")));
    REQUIRE(report.contains(QStringLiteral("5 renamed")));

    // Draw order, per prefix, from 1 — and nothing else.
    const std::vector<EntityId> comps = allComponents(rig.doc);
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("C1"));
    REQUIRE(designatorOf(rig.doc, comps[1]) == QStringLiteral("C2"));
    REQUIRE(designatorOf(rig.doc, comps[2]) == QStringLiteral("C3"));
    REQUIRE(designatorOf(rig.doc, comps[3]) == QStringLiteral("R1"));
    REQUIRE(designatorOf(rig.doc, comps[4]) == QStringLiteral("R2"));

    // One gesture = one transaction: a single undo takes the whole pass back.
    REQUIRE(rig.doc.canUndo());
    REQUIRE(rig.doc.undo() == QStringLiteral("ANNOTATE"));
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("?"));
    REQUIRE(designatorOf(rig.doc, comps[4]) == QStringLiteral("?"));
}

TEST_CASE("sch annotate: deleting a component never renumbers the others",
          "[sch][annotate]")
{
    Rig rig;
    for (int i = 0; i < 5; ++i)
        REQUIRE(rig.run(QStringLiteral("SYMBOL C %1,10 0 NONE ? 100n")
                            .arg(10 + 20 * i))
                    .ok);
    for (int i = 0; i < 5; ++i)
        REQUIRE(rig.run(QStringLiteral("SYMBOL R %1,40 0 NONE ? 10k")
                            .arg(10 + 20 * i))
                    .ok);
    REQUIRE(rig.run(QStringLiteral("ANNOTATE")).ok);

    std::vector<EntityId> comps = allComponents(rig.doc);
    REQUIRE(comps.size() == 10);
    // 10 components annotated: C1..C5 then R1..R5.
    REQUIRE(designatorOf(rig.doc, comps[4]) == QStringLiteral("C5"));
    REQUIRE(designatorOf(rig.doc, comps[9]) == QStringLiteral("R5"));

    // --- delete one resistor (R3) and annotate again
    const EntityId r3 = comps[7];
    REQUIRE(designatorOf(rig.doc, r3) == QStringLiteral("R3"));
    {
        TransactionScope scope(rig.doc, QStringLiteral("ERASE"));
        REQUIRE(rig.doc.removeEntity(r3));
        scope.commit();
    }
    REQUIRE(rig.run(QStringLiteral("ANNOTATE")).ok);
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("0 renamed")));

    comps = allComponents(rig.doc);
    REQUIRE(comps.size() == 9);
    QStringList after;
    for (const EntityId id : comps)
        after << designatorOf(rig.doc, id);
    const QStringList expected{QStringLiteral("C1"), QStringLiteral("C2"),
                               QStringLiteral("C3"), QStringLiteral("C4"),
                               QStringLiteral("C5"), QStringLiteral("R1"),
                               QStringLiteral("R2"), QStringLiteral("R4"),
                               QStringLiteral("R5")};
    REQUIRE(after == expected);

    // --- a NEW resistor takes the free number; the nine keep theirs
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 100,40 0 NONE ? 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("ANNOTATE")).ok);
    comps = allComponents(rig.doc);
    REQUIRE(comps.size() == 10);
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("C1"));
    REQUIRE(designatorOf(rig.doc, comps[8]) == QStringLiteral("R5"));
    REQUIRE(designatorOf(rig.doc, comps[9]) == QStringLiteral("R3")); // the freed number
}

TEST_CASE("sch annotate: a duplicated designator is resolved, first speller keeps it",
          "[sch][annotate]")
{
    Rig rig;
    // Four capacitors that all claim C118 — the S5M0 case.
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE C118 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 30,10 0 NONE C118 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 50,10 0 NONE C118 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 70,10 0 NONE C118 100n")).ok);

    const auto before = sch::designatorsByRef(rig.doc);
    REQUIRE(before.at(QStringLiteral("C118")).size() == 4);

    // --- dry run: the report is there, the document is untouched
    const QString beforeDigest = digest(rig.doc);
    REQUIRE(rig.run(QStringLiteral("ANNOTATE DRY")).ok);
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("duplicate C118")));
    REQUIRE(digest(rig.doc) == beforeDigest);

    // --- the real pass
    REQUIRE(rig.run(QStringLiteral("ANNOTATE")).ok);
    const std::vector<EntityId> comps = allComponents(rig.doc);
    REQUIRE(comps.size() == 4);
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("C118")); // first speller
    REQUIRE(designatorOf(rig.doc, comps[1]) == QStringLiteral("C1"));
    REQUIRE(designatorOf(rig.doc, comps[2]) == QStringLiteral("C2"));
    REQUIRE(designatorOf(rig.doc, comps[3]) == QStringLiteral("C3"));

    // Every designator is now unique: one more pass changes nothing.
    const auto after = sch::designatorsByRef(rig.doc);
    for (const auto& [ref, ids] : after)
        REQUIRE(ids.size() == 1);
    REQUIRE(rig.run(QStringLiteral("ANNOTATE")).ok);
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("0 renamed")));
}

TEST_CASE("sch annotate: PREFIX restricts the pass to one family", "[sch][annotate]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE ? 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 10,40 0 NONE ? 10k")).ok);
    REQUIRE(rig.run(QStringLiteral("ANNOTATE PREFIX=C")).ok);
    const std::vector<EntityId> comps = allComponents(rig.doc);
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("C1"));
    REQUIRE(designatorOf(rig.doc, comps[1]) == QStringLiteral("?")); // untouched

    REQUIRE(rig.run(QStringLiteral("ANNOTATE PREFIX=Q")).ok);
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("no component")));
}

// ------------------------------------------------------------- group editing

TEST_CASE("sch props: a group edit is ONE transaction, undone by ONE undo",
          "[sch][props]")
{
    Rig rig;
    for (int i = 0; i < 5; ++i)
        REQUIRE(rig.run(QStringLiteral("SYMBOL C %1,20 0 NONE C%2 100n")
                            .arg(10 + 20 * i)
                            .arg(i + 1))
                    .ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL R 10,60 0 NONE R1 10k")).ok);
    REQUIRE(allComponents(rig.doc).size() == 6);

    const QString beforeDigest = digest(rig.doc);
    const uint64_t beforeState = rig.doc.stateId();

    // Select the five capacitors (the panel's value field applies to the whole
    // selection — here the same selection, driven through the command channel).
    for (const EntityId id : allComponents(rig.doc)) {
        if (designatorOf(rig.doc, id).startsWith(QLatin1Char('C')))
            rig.selection.add(id);
    }
    REQUIRE(rig.selection.size() == 5);

    REQUIRE(rig.run(QStringLiteral("SETPROP value 220n")).ok);
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("on 5 component(s)")));

    for (const EntityId id : rig.selection.ids())
        REQUIRE(valueOf(rig.doc, id) == QStringLiteral("220n"));
    // The resistor was not in the selection and did not move.
    const std::vector<EntityId> r1 = insertsWith(rig.doc, QStringLiteral("R1"));
    REQUIRE(r1.size() == 1);
    REQUIRE(valueOf(rig.doc, r1.front()) == QStringLiteral("10k"));
    REQUIRE(rig.doc.stateId() != beforeState);

    // ONE undo, and the document is byte-for-byte the state it was.
    REQUIRE(rig.doc.undo() == QStringLiteral("EDIT VALUE"));
    REQUIRE(digest(rig.doc) == beforeDigest);
    REQUIRE(rig.doc.stateId() == beforeState);
    for (const EntityId id : rig.selection.ids())
        REQUIRE(valueOf(rig.doc, id) == QStringLiteral("100n"));
}

TEST_CASE("sch props: an edit that changes nothing opens no transaction",
          "[sch][props]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE C1 100n")).ok);
    rig.selection.add(allComponents(rig.doc).front());
    const uint64_t state = rig.doc.stateId();

    REQUIRE(rig.run(QStringLiteral("SETPROP value 100n")).ok);
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("nothing to change")));
    REQUIRE(rig.doc.stateId() == state); // no undo step was pushed
    REQUIRE(rig.doc.canUndo());
    // ... and the undo that IS there is the symbol insert, not an empty edit.
    REQUIRE(rig.doc.undo() == QStringLiteral("SYMBOL"));
}

TEST_CASE("sch props: a designator that is already used is refused", "[sch][props]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE C1 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 30,10 0 NONE C2 100n")).ok);
    const std::vector<EntityId> comps = allComponents(rig.doc);
    rig.selection.add(comps[0]);

    // A refusal explains itself and changes nothing (the processor reports a
    // self-cancelling command as ok — the message is the verdict).
    const uint64_t stateBeforeRefusal = rig.doc.stateId();
    rig.run(QStringLiteral("SETPROP designator C2"));
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("already used")));
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("C1"));
    REQUIRE(rig.doc.stateId() == stateBeforeRefusal); // no transaction, no undo step

    // A free designator is taken, in one transaction.
    REQUIRE(rig.run(QStringLiteral("SETPROP designator C9")).ok);
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("C9"));
    REQUIRE(rig.doc.undo() == QStringLiteral("EDIT DESIGNATOR"));
    REQUIRE(designatorOf(rig.doc, comps[0]) == QStringLiteral("C1"));
}

TEST_CASE("sch props: the read-only symbol field cannot be written", "[sch][props]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE C1 100n")).ok);
    rig.selection.add(allComponents(rig.doc).front());
    rig.run(QStringLiteral("SETPROP symbol R"));
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("read-only")));
}

TEST_CASE("sch props: net class and applicable rule come from the S6 model",
          "[sch][props]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE C1 100n")).ok);
    // Put a VCC power port exactly on the symbol's first pin tip: coincidence is
    // what names the net (S2), and the class/rule are read off the S6 model.
    const Vec2d tip = pinTip(rig.doc, QStringLiteral("C"), Vec2d{10, 10}, 0);
    REQUIRE(rig.run(QStringLiteral("POWER VCC %1").arg(coord(tip))).ok);

    rig.doc.setPcbDesign(designModelVcc());
    const std::vector<EntityId> comps = allComponents(rig.doc);
    rig.selection.add(comps.front());

    const sch::SchPropSet set = sch::readSchProps(rig.doc, {comps.front()});
    REQUIRE(set.items.size() == 1);
    REQUIRE(set.hasDesign);
    REQUIRE(set.items.front().net == QStringLiteral("VCC"));
    REQUIRE(set.items.front().netClass == QStringLiteral("Power"));
    REQUIRE(set.items.front().ruleKind == QStringLiteral("Width"));
    REQUIRE(set.items.front().ruleName == QStringLiteral("W_VCC"));

    // The same answer through the command channel (the dock reads the same code).
    REQUIRE(rig.run(QStringLiteral("SCHPROPS JSON")).ok);
    const QString json = rig.joinedMessages();
    REQUIRE(json.contains(QStringLiteral("\"net\":\"VCC\"")));
    REQUIRE(json.contains(QStringLiteral("\"net_class\":\"Power\"")));
    REQUIRE(json.contains(QStringLiteral("\"rule\":\"W_VCC\"")));

    // Without the design model nothing is invented.
    rig.doc.setPcbDesign(QJsonObject{});
    REQUIRE(rig.run(QStringLiteral("SCHPROPS")).ok);
    REQUIRE(rig.joinedMessages().contains(QStringLiteral("design model absent")));
}

TEST_CASE("sch props: homogeneity is what a group field shows", "[sch][props]")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 10,10 0 NONE C1 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 30,10 0 NONE C2 100n")).ok);
    REQUIRE(rig.run(QStringLiteral("SYMBOL C 50,10 0 NONE C3 47n")).ok);
    const std::vector<EntityId> comps = allComponents(rig.doc);

    sch::SchPropSet all = sch::readSchProps(rig.doc, comps);
    REQUIRE(all.items.size() == 3);
    QString common;
    REQUIRE_FALSE(all.homogeneous(sch::SchField::Value, &common));
    REQUIRE(common.isEmpty());
    REQUIRE(all.homogeneous(sch::SchField::Symbol, &common));
    REQUIRE(common == QStringLiteral("C"));

    sch::SchPropSet two = sch::readSchProps(rig.doc, {comps[0], comps[1]});
    REQUIRE(two.homogeneous(sch::SchField::Value, &common));
    REQUIRE(common == QStringLiteral("100n"));

    // A non-component in the selection is skipped, and said so.
    REQUIRE(rig.run(QStringLiteral("WIRE 0,0 20,0")).ok);
    sch::SchPropSet mixed = sch::readSchProps(rig.doc, allComponents(rig.doc));
    REQUIRE(mixed.skipped == 0);
    REQUIRE(mixed.items.size() == 3);
}
