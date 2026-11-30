#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <BRepPrimAPI_MakeBox.hxx>
#include <gp_Pnt.hxx>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/QueryJson.h"
#include "pcb/CrossSelect.h"
#include "pcb/RuleEdit.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"
#include "solid/SolidEntity.h"
#include "solid/SolidOps.h"

// PCB-B1 — ONE GESTURE, ONE UNDO (card t_6ffe1189, the practitioner's verdict).
//
// The claim this file measures, per editing command: `digest_before` → command →
// ONE `UNDO` → `digest_before` (byte-identical, not "close"), then ONE `REDO` →
// `digest_after`. The table below IS the diagnostic deliverable: it is built by
// running the real CommandProcessor, and a command that needs two undos is a red
// row, not an opinion.
//
// Two mechanisms answer the card:
//   * a single command wraps its whole write in ONE transaction (true for
//     E3/E4/M3 — this file PROVES it instead of quoting the comments);
//   * a GESTURE — several commands that belong to one user action — is grouped by
//     Document::beginGesture/endGesture, which coalesces the transactions
//     committed in between into ONE journal entry (see the [gesture] cases at the
//     bottom of this file).
//
// The counters are asserted, so the file is a contract: it goes red the day a
// command starts emitting a second undo step.

using namespace viki;
using Catch::Approx;

namespace {

// ------------------------------------------------------------------- the rig

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};

    Rig()
    {
        registerBuiltinCommands(processor);
        // documentWorkplane is keyed by Document address; start from XY.
        documentWorkplane(doc) = WorkPlane{};
    }

    bool submit(const QString& line, bool strict = true)
    {
        return processor.submit(line, strict).ok;
    }

    QString text() const
    {
        QStringList lines;
        for (const QString& m : ctx.messages())
            lines.push_back(m);
        return lines.join(QLatin1Char('\n'));
    }
};

// Build-time transaction (the scene, not the gesture).
struct BuildTx {
    Document& doc;
    explicit BuildTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("build")); }
    ~BuildTx() { doc.commitTransaction(); }
};

// The identity the JOURNAL must restore, as ONE string: the entities in draw
// order (io/QueryJson.h::documentDigest, which is what "one Ctrl+Z restores the
// document exactly" is measured with) PLUS the two document-level objects a
// Change::Design can carry — the design model and the Components6 table.
//
// WHY the extra slots: `documentDigest` measures ENTITIES only, by design. A rule
// edit therefore leaves it untouched, and a depth check built on it alone would
// read "nothing changed" and pass with ZERO undos — an instrument that cannot
// fail is not a proof. MEASURED on this file's own table before the design slots
// entered the identity: `RULESET APPLY` and `PCBRULE SET` came out `moved:false`,
// their undo count was unreadable.
QString stateDigest(const Document& doc)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(queryjson::documentDigest(doc).toLatin1());
    hash.addData(pcb::designHash(doc.pcbDesign()).toLatin1());
    hash.addData(QJsonDocument(doc.pcbComponents()).toJson(QJsonDocument::Compact));
    return QString::fromLatin1(hash.result().toHex());
}

// ------------------------------------------------------------------ fixtures

EntityId addRectPad(Document& doc, const Vec2d& c, double size, int layer, const QString& net,
                    const QString& comp, const QString& pad)
{
    const double h = size / 2.0;
    std::vector<PolyVertex> verts{PolyVertex{Vec2d{c.x - h, c.y - h}, 0.0},
                                  PolyVertex{Vec2d{c.x + h, c.y - h}, 0.0},
                                  PolyVertex{Vec2d{c.x + h, c.y + h}, 0.0},
                                  PolyVertex{Vec2d{c.x - h, c.y + h}, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), true);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    p->setExtraValue(QStringLiteral("pcb.net"), net);
    p->setExtraValue(QStringLiteral("pcb.layer"), layer);
    p->setExtraValue(QStringLiteral("pcb.comp"), comp);
    p->setExtraValue(QStringLiteral("pcb.pad"), pad);
    return doc.addEntity(std::move(p));
}

EntityId addTrack(Document& doc, const Vec2d& a, const Vec2d& b, double width, int layer,
                  const QString& net)
{
    std::vector<PolyVertex> verts{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), false);
    p->setWidth(width);
    p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    p->setExtraValue(QStringLiteral("pcb.net"), net);
    p->setExtraValue(QStringLiteral("pcb.layer"), layer);
    return doc.addEntity(std::move(p));
}

EntityId addLine(Document& doc, const Vec2d& a, const Vec2d& b)
{
    return doc.addEntity(std::make_unique<LineEntity>(a, b));
}

// How many entities carry a `pcb.role` tag (optionally of one net) — the count a
// row's verify uses to prove the gesture did the work it claims.
int countRole(const Document& doc, const QString& role, const QString& net = QString())
{
    int n = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != role)
            continue;
        if (!net.isEmpty() && e->extra().value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        ++n;
    }
    return n;
}

EntityId addBox(Document& doc, double x, double y, double z)
{
    return doc.addEntity(
        std::make_unique<SolidEntity>(BRepPrimAPI_MakeBox(gp_Pnt(x, y, z), 10, 10, 10).Shape()));
}

pcb::DesignRule makeRule(const QString& kind, const QString& name, const QString& param,
                         const QString& value)
{
    pcb::DesignRule r;
    r.kind = kind;
    r.name = name;
    r.priority = 1;
    r.scope1 = QStringLiteral("All");
    r.scope2 = QStringLiteral("All");
    if (!param.isEmpty())
        r.params.push_back(pcb::makeRuleParam(param, value));
    return r;
}

pcb::RuleSet makeSet(const QString& name, int priority, bool applied,
                     std::vector<pcb::DesignRule> rules)
{
    pcb::RuleSet s;
    s.name = name;
    s.priority = priority;
    s.applied = applied;
    s.source = QStringLiteral("test");
    for (pcb::DesignRule& r : rules)
        s.rules.rules.push_back(r);
    return s;
}

// The three rules a route asks for, plus a Clearance gap — the reference board's
// own vocabulary, so a rule edit below is an edit of a rule that EXISTS.
std::vector<pcb::DesignRule> boardRules(double widthMm, double gapMm)
{
    pcb::DesignRule width = makeRule(QStringLiteral("Width"), QStringLiteral("Width"),
                                     QStringLiteral("MINLIMIT"), QStringLiteral("0.1mm"));
    width.params.push_back(
        pcb::makeRuleParam(QStringLiteral("MAXLIMIT"), QStringLiteral("10mm")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFEREDWIDTH"),
                                              QString::number(widthMm, 'f', 4)
                                                  + QStringLiteral("mm")));
    return {width,
            makeRule(QStringLiteral("Clearance"), QStringLiteral("Clearance"),
                     QStringLiteral("GAP"),
                     QString::number(gapMm, 'f', 4) + QStringLiteral("mm")),
            makeRule(QStringLiteral("RoutingCorners"), QStringLiteral("RoutingCorners"),
                     QStringLiteral("CORNERSTYLE"), QStringLiteral("45-Degree"))};
}

pcb::NetClassSet allNets()
{
    pcb::NetClassSet set;
    pcb::NetClass all;
    all.name = QStringLiteral("All Nets");
    all.code = 0;
    all.kind = pcb::ClassKind::Net;
    all.superClass = true;
    set.classes.push_back(all);
    return set;
}

// The design model in force, with a STAGED set so RULESET APPLY has something to
// bring in. Written OUTSIDE a transaction (build path, not edit path).
void designInForce(Rig& r)
{
    pcb::RuleLibrary lib;
    REQUIRE(lib.add(makeSet(QStringLiteral("board"), 1, true, boardRules(0.25, 0.2))));
    REQUIRE(lib.add(makeSet(QStringLiteral("alt"), 2, false,
                            {makeRule(QStringLiteral("Clearance"),
                                      QStringLiteral("Clearance"),
                                      QStringLiteral("GAP"), QStringLiteral("0.1500mm"))})));
    r.doc.setPcbDesign(pcb::pcbDesignToJson(allNets(), lib));
}

// Components6 table: REPOSITION / ARRANGE must move the ORIGIN with the copper,
// so the gesture writes one Change::Design as well as the pads — and it still
// has to be ONE undo.
void componentsTable(Rig& r, const QStringList& refs, const std::vector<Vec2d>& origins)
{
    QJsonArray rows;
    for (int i = 0; i < refs.size(); ++i) {
        rows.append(QJsonObject{{QStringLiteral("designator"), refs.at(i)},
                                {QStringLiteral("x"), origins[size_t(i)].x},
                                {QStringLiteral("y"), origins[size_t(i)].y}});
    }
    r.doc.setPcbComponents(QJsonObject{{QStringLiteral("components"), rows}});
}

// A .vkd on disk that SELECTPCB can open: the cross-selection names the board's
// components by REF, the sheet only has to exist.
QString writeSheetFile(const QTemporaryDir& dir)
{
    Document sheet;
    sheet.beginTransaction(QStringLiteral("sheet"));
    sheet.addEntity(std::make_unique<LineEntity>(Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}));
    sheet.commitTransaction();
    const QString path = dir.filePath(QStringLiteral("sheet.vkd"));
    QString error;
    REQUIRE(NativeStore::save(sheet, path, error));
    return path;
}

// A board scene: two SIG pads (U1, U2) and a neighbour of another net.
void sigBoard(Rig& r, bool withComponents = false, bool withDesign = true)
{
    if (withDesign)
        designInForce(r);
    {
        BuildTx tx(r.doc);
        addRectPad(r.doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"),
                   QStringLiteral("U1"), QStringLiteral("1"));
        addRectPad(r.doc, Vec2d{10.0, 10.0}, 1.0, 1, QStringLiteral("SIG"),
                   QStringLiteral("U2"), QStringLiteral("2"));
        addRectPad(r.doc, Vec2d{30.0, 0.0}, 1.0, 1, QStringLiteral("OTHER"),
                   QStringLiteral("U3"), QStringLiteral("3"));
    }
    if (withComponents)
        componentsTable(r, {QStringLiteral("U1"), QStringLiteral("U2")},
                        {Vec2d{0.0, 0.0}, Vec2d{10.0, 10.0}});
}

// ------------------------------------------------------------- the measurement

// One row of the table. `undos` / `redos` are MEASURED, never assumed.
struct Row {
    QString command;
    int undos = -1;     // UNDO calls needed to reach digest_before (-1 = never)
    int redos = -1;     // REDO calls needed to reach digest_after back
    bool moved = false; // did the gesture change the document at all?
    QString note;
};

struct Gesture {
    QString name;
    std::function<void(Rig&)> build;
    std::function<void(Rig&)> act;
    // Optional: what the gesture must have DONE before it is undone. Without it a
    // row could pass on an empty gesture (a command that refused writes nothing
    // and any depth check reads 1). Runs after `act`, inside the measurement.
    std::function<void(Rig&)> verify;

    Gesture() = default;
    Gesture(QString n, std::function<void(Rig&)> b, std::function<void(Rig&)> a,
            std::function<void(Rig&)> v = {})
        : name(std::move(n)), build(std::move(b)), act(std::move(a)), verify(std::move(v))
    {
    }
};

// Runs one gesture and measures the journal depth of it:
//   before → act → after, UNDO until before, REDO until after.
Row measure(const Gesture& g, int cap = 40)
{
    Rig rig;
    g.build(rig);
    const QString before = stateDigest(rig.doc);

    g.act(rig);
    REQUIRE_FALSE(rig.doc.inTransaction()); // a leaked transaction disables undo
    if (g.verify)
        g.verify(rig);
    const QString after = stateDigest(rig.doc);

    Row row;
    row.command = g.name;
    row.moved = (after != before);
    row.undos = 0;
    row.redos = 0;

    // ---- undo, all the way back to the initial digest.
    while (row.undos < cap) {
        if (!rig.submit(QStringLiteral("UNDO")))
            break;
        ++row.undos;
        if (stateDigest(rig.doc) == before)
            break;
        if (rig.doc.stateId() == 0)
            break; // walked past the start: the digest will never match
    }
    if (stateDigest(rig.doc) != before) {
        row.undos = -1;
        row.note = QStringLiteral("UNDO never got back to the initial digest");
        return row;
    }

    // ---- redo, all the way forward again: the pair must be symmetric.
    while (row.redos < cap) {
        if (!rig.submit(QStringLiteral("REDO")))
            break;
        ++row.redos;
        if (stateDigest(rig.doc) == after)
            break;
    }
    if (stateDigest(rig.doc) != after) {
        row.redos = -1;
        row.note = QStringLiteral("REDO never got back to the gesture's digest");
    }
    return row;
}

// ------------------------------------------------------------------ the table

std::vector<Gesture> table()
{
    std::vector<Gesture> rows;

    // ---- E3: the routing gesture, both faces of it.
    rows.push_back({QStringLiteral("PCBROUTE (one line, 2 hops)"),
                    [](Rig& r) { sigBoard(r, false, true); },
                    [](Rig& r) {
                        REQUIRE(r.submit(QStringLiteral("PCBROUTE NET SIG 0,0 10,0 10,10")));
                    },
                    [](Rig& r) {
                        // Two hops, two segments — the line really laid copper.
                        CHECK(countRole(r.doc, QStringLiteral("track"), QStringLiteral("SIG"))
                              == 2);
                    }});

    rows.push_back({QStringLiteral("PCBROUTE (interactive gesture, 3 hops + Enter)"),
                    [](Rig& r) { sigBoard(r, false, true); },
                    [](Rig& r) {
                        REQUIRE(r.submit(QStringLiteral("PCBROUTE NET SIG"), false));
                        REQUIRE(r.processor.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}))
                                    .pending);
                        REQUIRE(r.processor.provideInput(InputValue::makePoint(Vec2d{3.0, 0.0}))
                                    .pending);
                        REQUIRE(r.processor.provideInput(InputValue::makePoint(Vec2d{3.0, 3.0}))
                                    .pending);
                        REQUIRE(r.processor.provideInput(InputValue::makePoint(Vec2d{10.0, 10.0}))
                                    .pending);
                        REQUIRE(r.processor.provideInput(InputValue::makeFinish()).ok);
                    },
                    [](Rig& r) {
                        // THE row the practitioner named: a route laid click by
                        // click, three segments written before the gesture ended,
                        // and one UNDO takes all three back.
                        CHECK(countRole(r.doc, QStringLiteral("track"), QStringLiteral("SIG"))
                              == 3);
                        CHECK(r.doc.undoDepth() == 2); // the scene, then the route
                    }});

    // ---- E3: the two track edits.
    rows.push_back({QStringLiteral("PCBTRACKMOVE (end of a 3-segment route)"),
                    [](Rig& r) {
                        BuildTx tx(r.doc);
                        addTrack(r.doc, Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                        addTrack(r.doc, Vec2d{5.0, 0.0}, Vec2d{5.0, 5.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                    },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("PCBTRACKMOVE 5,0 8,0"))); }});

    rows.push_back({QStringLiteral("PCBTRACKDEL NET (the whole route of a net)"),
                    [](Rig& r) {
                        BuildTx tx(r.doc);
                        addRectPad(r.doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"),
                                   QStringLiteral("U1"), QStringLiteral("1"));
                        addTrack(r.doc, Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                        addTrack(r.doc, Vec2d{5.0, 0.0}, Vec2d{10.0, 0.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                        addTrack(r.doc, Vec2d{0.0, 0.0}, Vec2d{0.0, 5.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                    },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("PCBTRACKDEL NET SIG"))); }});

    // ---- PCB-A3: the mouse gesture with no mouse.
    rows.push_back({QStringLiteral("PCBDRAG COMPONENT (pads + designator)"),
                    [](Rig& r) {
                        BuildTx tx(r.doc);
                        addRectPad(r.doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"),
                                   QStringLiteral("U1"), QStringLiteral("1"));
                        addRectPad(r.doc, Vec2d{5.0, 0.0}, 1.0, 1, QStringLiteral("SIG"),
                                   QStringLiteral("U1"), QStringLiteral("2"));
                    },
                    [](Rig& r) {
                        REQUIRE(r.submit(QStringLiteral("PCBDRAG COMPONENT U1 0,0 10,3 NODRC")));
                    }});

    // ---- M3: placement from the cross-selection.
    rows.push_back({QStringLiteral("REPOSITION (2 components, origins follow)"),
                    [](Rig& r) {
                        QTemporaryDir dir;
                        REQUIRE(dir.isValid());
                        const QString sheet = writeSheetFile(dir);
                        sigBoard(r, true, true);
                        REQUIRE(r.submit(QStringLiteral("SELECTPCB %1 REFS U1 U2").arg(sheet)));
                    },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("REPOSITION 20,20 40,20"))); },
                    [](Rig& r) {
                        // Both parts moved, AND the Components6 origin followed —
                        // the gesture wrote entities and a document object, and
                        // still owes exactly one journal step for both.
                        for (const QString& ref :
                             {QStringLiteral("U1"), QStringLiteral("U2")}) {
                            const pcb::BoardComponent* c =
                                pcb::findComponent(pcb::boardComponents(r.doc), ref);
                            REQUIRE(c != nullptr);
                            CHECK(c->anchor.x == Approx(ref == QLatin1String("U1") ? 20.0
                                                                                  : 40.0));
                        }
                        const QJsonArray comps6 = r.doc.pcbComponents()
                                                      .value(QStringLiteral("components"))
                                                      .toArray();
                        REQUIRE(comps6.size() == 2);
                        CHECK(comps6.at(0).toObject().value(QStringLiteral("x")).toDouble()
                              == Approx(20.0));
                    }});

    rows.push_back({QStringLiteral("ARRANGE (2 components in a rectangle)"),
                    [](Rig& r) {
                        QTemporaryDir dir;
                        REQUIRE(dir.isValid());
                        const QString sheet = writeSheetFile(dir);
                        sigBoard(r, true, true);
                        REQUIRE(r.submit(QStringLiteral("SELECTPCB %1 REFS U1 U2").arg(sheet)));
                    },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("ARRANGE 0,0 40,40"))); }});

    // ---- gloss: several merges in one gesture.
    rows.push_back({QStringLiteral("PCBGLOSS WHERE IsTrack (merge + straighten)"),
                    [](Rig& r) {
                        BuildTx tx(r.doc);
                        addTrack(r.doc, Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                        addTrack(r.doc, Vec2d{5.0, 0.0}, Vec2d{10.0, 0.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                        addTrack(r.doc, Vec2d{10.0, 0.0}, Vec2d{15.0, 0.0}, 0.25, 1,
                                 QStringLiteral("SIG"));
                    },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("PCBGLOSS WHERE IsTrack"))); },
                    [](Rig& r) {
                        // Three collinear segments became one: the merge is real,
                        // and it is still one undo step.
                        CHECK(countRole(r.doc, QStringLiteral("track"), QStringLiteral("SIG"))
                              == 1);
                    }});

    // ---- E4: the design model (an object that is not an entity).
    rows.push_back({QStringLiteral("RULESET APPLY (stage a set into force)"),
                    [](Rig& r) { designInForce(r); },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("RULESET APPLY alt"))); }});

    rows.push_back({QStringLiteral("PCBRULE SET (edit one rule value)"),
                    [](Rig& r) { designInForce(r); },
                    [](Rig& r) {
                        REQUIRE(r.submit(
                            QStringLiteral("PCBRULE SET board Width PREFEREDWIDTH 0.4mm")));
                    }});

    // ---- 3D: a placement of a solid.
    {
        auto box = std::make_shared<EntityId>(kInvalidEntityId);
        rows.push_back({QStringLiteral("MOVE3D (one solid)"),
                        [box](Rig& r) {
                            BuildTx tx(r.doc);
                            *box = addBox(r.doc, 0.0, 0.0, 0.0);
                        },
                        [box](Rig& r) {
                            REQUIRE(r.submit(QStringLiteral("MOVE3D 5 -3 2 %1").arg(*box)));
                        }});
    }

    // ---- 2D: a transform and a delete of a set.
    rows.push_back({QStringLiteral("MOVE (2D, a set of two lines)"),
                    [](Rig& r) {
                        BuildTx tx(r.doc);
                        addLine(r.doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0});
                        addLine(r.doc, Vec2d{0.0, 5.0}, Vec2d{10.0, 5.0});
                    },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("MOVE 1 2 0,0 5,0"))); }});

    rows.push_back({QStringLiteral("ERASE (2D, a set of two lines)"),
                    [](Rig& r) {
                        BuildTx tx(r.doc);
                        addLine(r.doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0});
                        addLine(r.doc, Vec2d{0.0, 5.0}, Vec2d{10.0, 5.0});
                    },
                    [](Rig& r) { REQUIRE(r.submit(QStringLiteral("ERASE 1 2"))); }});

    // ---- PCB-A4: a copper zone (the create writes contour + fill).
    rows.push_back({QStringLiteral("PCBPOLY (create a copper zone)"),
                    [](Rig& r) { sigBoard(r, false, true); },
                    [](Rig& r) {
                        REQUIRE(r.submit(QStringLiteral("PCBPOLY SIG 1 5,-5 15,-5 15,5 5,5")));
                    }});

    return rows;
}

} // namespace

TEST_CASE("undo/redo: every editing command is ONE gesture — one UNDO, one REDO",
          "[undo][gesture]")
{
    const std::vector<Gesture> rows = table();
    std::vector<Row> measured;
    measured.reserve(rows.size());

    for (const Gesture& g : rows) {
        const Row row = measure(g);
        INFO("command: " << row.command.toStdString());
        CHECK(row.moved);      // the gesture has to DO something
        CHECK(row.undos == 1); // the whole gesture, one Ctrl+Z
        CHECK(row.redos == 1); // and one Ctrl+Y puts it back
        if (!row.note.isEmpty())
            UNSCOPED_INFO(row.note.toStdString());
        measured.push_back(row);
    }

    // The table itself, printed on failure AND on success (`-s`), so the
    // diagnostic deliverable is reproducible from the test output.
    QString report;
    for (const Row& r : measured)
        report += QStringLiteral("%1 | undo %2 | redo %3\n")
                      .arg(r.command)
                      .arg(r.undos)
                      .arg(r.redos);
    WARN("measured journal depth per editing command:\n" + report.toStdString());
}

// ---------------------------------------------------------------------------
// THE COMPOSITE ACTION: several commands, ONE Ctrl+Z (Document::beginGesture).
//
// This is the shape the practitioner named — a user action that is not one
// command. Measured on the journal, not asserted from the doc comment: depth
// before/after, the dirty flag DURING the action, refusal of undo while open,
// symmetry of the pair, and the abort that leaves nothing behind.
// ---------------------------------------------------------------------------

namespace {

// Two 2D lines: the scene the composite cases edit.
void twoLines(Rig& r)
{
    BuildTx tx(r.doc);
    addLine(r.doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0});
    addLine(r.doc, Vec2d{0.0, 5.0}, Vec2d{10.0, 5.0});
}

} // namespace

TEST_CASE("gesture: two commands inside one gesture are ONE undo, and ONE redo",
          "[undo][gesture]")
{
    Rig rig;
    twoLines(rig);
    const QString before = stateDigest(rig.doc);
    REQUIRE(rig.doc.undoDepth() == 1); // the scene itself, one step

    rig.doc.beginGesture(QStringLiteral("MOVE+ERASE"));
    CHECK(rig.doc.inGesture());
    CHECK(rig.doc.gestureDepth() == 1);
    REQUIRE(rig.submit(QStringLiteral("MOVE 1 0,0 5,0")));
    REQUIRE(rig.submit(QStringLiteral("ERASE 2")));
    CHECK(rig.doc.gestureTransactionCount() == 2);

    // Nothing has reached the journal yet — and the document still reads as
    // MODIFIED, because it is: a half-built gesture is not a saved state.
    CHECK(rig.doc.undoDepth() == 1);
    CHECK(rig.doc.stateId() != 0);

    // Undo/redo refuse while the gesture is open: there is no "half a past state".
    CHECK(rig.doc.undo().isEmpty());
    CHECK(rig.doc.redo().isEmpty());
    CHECK_FALSE(rig.doc.canUndo());
    CHECK_FALSE(rig.doc.canRedo());

    rig.doc.endGesture();
    CHECK_FALSE(rig.doc.inGesture());
    CHECK(rig.doc.undoDepth() == 2); // exactly ONE new step for TWO commands

    const QString after = stateDigest(rig.doc);
    CHECK(after != before);

    // One UNDO takes back both commands (the move AND the deletion).
    REQUIRE(rig.submit(QStringLiteral("UNDO")));
    CHECK(stateDigest(rig.doc) == before);
    REQUIRE(rig.doc.entity(2) != nullptr);
    // One REDO puts both back.
    REQUIRE(rig.submit(QStringLiteral("REDO")));
    CHECK(stateDigest(rig.doc) == after);
    CHECK(rig.doc.entity(2) == nullptr);
}

TEST_CASE("gesture: abortGesture drops every command of the action", "[undo][gesture]")
{
    Rig rig;
    twoLines(rig);
    const QString before = stateDigest(rig.doc);
    const uint64_t state0 = rig.doc.stateId();

    rig.doc.beginGesture(QStringLiteral("MOVE+ERASE"));
    REQUIRE(rig.submit(QStringLiteral("MOVE 1 0,0 5,0")));
    REQUIRE(rig.submit(QStringLiteral("ERASE 2")));
    CHECK(stateDigest(rig.doc) != before);

    rig.doc.abortGesture();
    CHECK_FALSE(rig.doc.inGesture());
    CHECK(stateDigest(rig.doc) == before); // geometry AND the deleted line
    CHECK(rig.doc.undoDepth() == 1);       // no step was added
    CHECK(rig.doc.stateId() == state0);    // and the dirty flag goes back too
    CHECK(rig.doc.undoDepth() == 1);
}

TEST_CASE("gesture: an empty gesture is not a step, and nesting hands up to the outer",
          "[undo][gesture]")
{
    Rig rig;
    twoLines(rig);
    const QString before = stateDigest(rig.doc);

    // ---- nested: the inner end does NOT push, the outer end does.
    rig.doc.beginGesture(QStringLiteral("OUTER"));
    {
        rig.doc.beginGesture(QStringLiteral("INNER"));
        REQUIRE(rig.submit(QStringLiteral("MOVE 1 0,0 5,0")));
        CHECK(rig.doc.gestureDepth() == 2);
        rig.doc.endGesture();
        CHECK(rig.doc.inGesture());       // still inside OUTER
        CHECK(rig.doc.undoDepth() == 1);  // nothing pushed
    }
    REQUIRE(rig.submit(QStringLiteral("ERASE 2")));
    rig.doc.endGesture();
    CHECK(rig.doc.undoDepth() == 2); // ONE step for two commands across two levels

    const QString nested = stateDigest(rig.doc);
    REQUIRE(rig.submit(QStringLiteral("UNDO")));
    CHECK(stateDigest(rig.doc) == before);

    // ---- empty: a gesture that wrote nothing is not a step in the journal.
    rig.doc.beginGesture(QStringLiteral("NOTHING"));
    // A command that refuses writes nothing at all (ERASE names an id that is
    // not there): the gesture must not turn that into an empty Ctrl+Z.
    rig.submit(QStringLiteral("ERASE 999"), true);
    rig.doc.endGesture();
    CHECK(rig.doc.undoDepth() == 1);
    CHECK(stateDigest(rig.doc) == before);
    CHECK(nested != before);
}

TEST_CASE("gesture: a design-model edit and an entity edit inside one gesture are one step",
          "[undo][gesture]")
{
    // The two kinds the journal carries apart (Change::Entity vs Change::Design)
    // must coalesce together: this is the row that a rule-only grouping would
    // have missed.
    Rig rig;
    designInForce(rig);
    {
        BuildTx tx(rig.doc);
        addLine(rig.doc, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0});
    }
    const QString before = stateDigest(rig.doc);

    rig.doc.beginGesture(QStringLiteral("RULE+ERASE"));
    REQUIRE(rig.submit(QStringLiteral("PCBRULE SET board Width PREFEREDWIDTH 0.4mm")));
    REQUIRE(rig.submit(QStringLiteral("ERASE 1")));
    rig.doc.endGesture();

    const QString after = stateDigest(rig.doc);
    CHECK(after != before);
    CHECK(rig.doc.undoDepth() == 2); // the scene, then the gesture

    REQUIRE(rig.submit(QStringLiteral("UNDO")));
    CHECK(stateDigest(rig.doc) == before); // the rule value AND the line
    REQUIRE(rig.submit(QStringLiteral("REDO")));
    CHECK(stateDigest(rig.doc) == after);
}
