#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <vector>

#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonObject>
#include <QStringList>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Connectivity.h"
#include "pcb/Inspect.h"
#include "pcb/NetIndex.h"
#include "pcb/DesignRules.h"
#include "pcb/NetClass.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

#include "PcbPourFixture.h"

// PCB-B2 / M10 — THE CONNECTIVITY INDEX AND « LE VIF ».
//
// The card's first acceptance criterion is a comparison, not a smoke test: the
// index must answer EXACTLY what PCBINSPECT NET answers on EVERY net of the two
// reference boards — counts, pad refs, and the object ids — and the reverse map
// must answer what PCBINSPECT <component> answers for every designator.
//
// The second criterion is the one the practitioner left « [non jugé] »: can the
// index stay right WITHOUT a full rescan after a mutation? The answer here is a
// measurement, not an opinion:
//   * the delta path is used (Document's change journal), it touches only the
//     entities the mutation wrote, and the resulting index is byte-identical
//     (same sha256 digest) to a full rebuild of the same document;
//   * when the journal cannot reach back, sync() rebuilds and SAYS SO.
// Costs in microseconds for both paths are asserted to be non-negative and
// reported through WARN so the DEVLOG number is reproducible from the test run.
//
// The reference boards live outside the repository: every real-board case SKIPs
// when they are absent, it never goes red.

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

EntityId addPad(Document& doc, const Vec2d& c, double size, int layer, const QString& net,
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
    if (!comp.isEmpty())
        p->setExtraValue(QStringLiteral("pcb.comp"), comp);
    if (!pad.isEmpty())
        p->setExtraValue(QStringLiteral("pcb.pad"), pad);
    return doc.addEntity(std::move(p));
}

// A board that states the three rules a route asks for (same vocabulary as the
// reference boards: PREFEREDWIDTH, CORNERSTYLE, WIDTH/HOLEWIDTH).
pcb::NetClassSet allNetsClassSet()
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

pcb::DesignRule designRule(const QString& kind, const QString& name, const QString& param,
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

pcb::RuleLibrary routingRules(double widthMm = 0.25, double gapMm = 0.2)
{
    pcb::DesignRule width = designRule(QStringLiteral("Width"), QStringLiteral("Width"),
                                       QStringLiteral("MINLIMIT"),
                                       QString::number(widthMm, 'f', 4) + QStringLiteral("mm"));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"),
                                              QStringLiteral("10mm")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFEREDWIDTH"),
                                              QString::number(widthMm, 'f', 4)
                                                  + QStringLiteral("mm")));
    std::vector<pcb::DesignRule> rules{
        width,
        designRule(QStringLiteral("Clearance"), QStringLiteral("Clearance"),
                   QStringLiteral("GAP"), QString::number(gapMm, 'f', 4) + QStringLiteral("mm")),
        designRule(QStringLiteral("RoutingCorners"), QStringLiteral("RoutingCorners"),
                   QStringLiteral("CORNERSTYLE"), QStringLiteral("45-Degree")),
    };
    pcb::RuleSet s;
    s.name = QStringLiteral("board");
    s.priority = 1;
    s.applied = true;
    s.source = QStringLiteral("test");
    for (pcb::DesignRule& r : rules)
        s.rules.rules.push_back(r);
    pcb::RuleLibrary lib;
    lib.add(s);
    return lib;
}

std::vector<EntityId> sortedIds(std::vector<EntityId> ids)
{
    std::sort(ids.begin(), ids.end());
    return ids;
}

} // namespace

// ------------------------------------------------------- index == the commands

TEST_CASE("netindex: answers exactly what PCBINSPECT NET answers, on every net",
          "[pcbnetindex][pcb][board]")
{
    for (const char* board : {"S5M0PCBA1", "S5M0PCBB1"}) {
        if (!haveBoard(board))
            continue; // no reference kit on this machine
        INFO("board " << board);
        const PcbDocImportResult imp = importPcbDoc(pcbRef(board));
        REQUIRE(imp.ok);
        REQUIRE(imp.document != nullptr);
        const Document& doc = *imp.document;

        pcb::NetIndex index;
        index.rebuild(doc);

        // The counters buildConnectivity reports, so the index cannot quietly
        // count a different universe.
        const pcb::Connectivity conn = pcb::buildConnectivity(doc);
        CHECK(int(conn.nets.size()) == int(index.nets().size()));
        CHECK(conn.pads == index.pads);
        CHECK(conn.padsWithoutNet == index.padsWithoutNet);
        CHECK(conn.copperObjects == index.copperObjects);
        CHECK(conn.copperWithoutNet == index.copperWithoutNet);
        CHECK(index.unknownRoles == 0); // no role the reader did not classify

        int comparedNets = 0;
        int comparedObjects = 0;
        for (const pcb::NetNode& node : conn.nets) {
            const pcb::NetInfo n = pcb::inspectNet(doc, node.name);
            REQUIRE(n.valid);
            const pcb::NetIndexEntry* e = index.net(node.name);
            REQUIRE(e != nullptr); // a net PCBINSPECT knows, the index knows
            INFO("net " << node.name.toStdString());
            CHECK(e->name == n.name);
            CHECK(e->pads == n.pads);
            CHECK(e->tracks == n.tracks);
            CHECK(e->arcs == n.arcs);
            CHECK(e->vias == n.vias);
            CHECK(e->fills == n.fills);
            CHECK(e->regions == n.regions);
            CHECK(e->copper() == n.copper());
            CHECK(e->tagged == n.tagged);
            CHECK(e->padRefs == n.padRefs);
            // The objects ON the net, as a set of ids — the card's "exhaustive,
            // not a sample": every net, every object.
            std::vector<EntityId> mine;
            for (const pcb::NetObjectRef& o : e->objects)
                mine.push_back(o.id);
            CHECK(sortedIds(mine) == sortedIds(n.ids));
            // The reverse map answers the same thing for each of those objects.
            for (const EntityId id : n.ids)
                CHECK(index.netOf(id) == node.name);
            comparedNets += 1;
            comparedObjects += int(n.ids.size());
        }
        REQUIRE(comparedNets == int(conn.nets.size()));
        CHECK(comparedObjects > 0);

        // The component side, the other half of the tree: for every designator the
        // board carries, the index repeats PCBINSPECT <component>.
        int comparedComponents = 0;
        for (const QString& designator : pcb::componentDesignators(doc)) {
            const pcb::ComponentInfo c = pcb::inspectComponent(doc, designator);
            REQUIRE(c.valid);
            const pcb::ComponentIndexEntry* ce = index.component(designator);
            REQUIRE(ce != nullptr);
            INFO("component " << designator.toStdString());
            CHECK(ce->pads == c.padNames);
            CHECK(ce->nets == c.nets);
            CHECK(ce->ids == sortedIds(c.ids));
            // component -> nets -> object is a round trip: each net the component
            // claims lists at least one of its pads.
            for (const QString& net : c.nets) {
                const pcb::NetIndexEntry* ne = index.net(net);
                REQUIRE(ne != nullptr);
                CHECK(ne->components.contains(designator));
            }
            CHECK(index.netsOfComponent(designator) == c.nets);
            comparedComponents += 1;
        }
        REQUIRE(comparedComponents == int(pcb::componentDesignators(doc).size()));
        CHECK(comparedComponents > 0);

        // A second full build gives the same digest: the digest is a function of
        // the document, not of the order things were read in.
        pcb::NetIndex again;
        again.rebuild(doc);
        CHECK(again.digest() == index.digest());
        CHECK(index.digest().startsWith(QLatin1String("sha256:")));
    }
}

// ------------------------------------------------------------- le vif, mesuré

TEST_CASE("netindex: stays live across a real route, and the delta equals a rebuild",
          "[pcbnetindex][pcb][board]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");

    const PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    Document& doc = *imp.document;
    pcb::NetClassSet classes = imp.classSet;
    pcb::RuleLibrary lib = imp.ruleLibrary;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);

    // PCB-POURS-B — the file's GND fill IS copper for PCBDRC now (PcbPourFixture.h):
    // this case proves the net index mechanism, so the pours leave the fixture first.
    REQUIRE(removePours(doc) > 0);

    pcb::NetIndex index;
    index.rebuild(doc);
    const QString digestBefore = index.digest();
    const int objectsBefore = int(index.net(QStringLiteral("NetD10_1"))->objects.size());
    const int tracksBefore = index.net(QStringLiteral("NetD10_1"))->tracks;

    // The route of the E3 test, taken from the board itself (never hard-coded):
    // take the existing copper of NetD10_1 away and lay three segments.
    Vec2d padA, padB;
    bool haveA = false, haveB = false;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != QLatin1String("NetD10_1"))
            continue;
        const QString comp = x.value(QStringLiteral("pcb.comp")).toString();
        if (comp == QLatin1String("D10"))
            padA = e->bounds().center(), haveA = true;
        else if (comp == QLatin1String("R114"))
            padB = e->bounds().center(), haveB = true;
    }
    REQUIRE(haveA);
    REQUIRE(haveB);

    pcb::RouteReport rep;
    pcb::DeleteReport del;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        del = pcb::deleteCopper(doc, {}, QStringLiteral("NetD10_1"), /*wholeNet=*/true);
        pcb::RouteRequest req;
        req.net = QStringLiteral("NetD10_1");
        req.layer = 1;
        req.points = {{padA, 0}, {Vec2d{padA.x, padB.y + 1.85}, 0}, {padB, 0}};
        rep = pcb::traceRoute(doc, req, classes, lib, matrix);
        REQUIRE(rep.ok);
        tx.commit();
    }
    REQUIRE(rep.segments == 3);

    // THE LIVE HALF: no rebuild command, no rescan — the document says what it
    // touched and the index patches exactly that.
    const bool deltaPath = index.sync(doc);
    CHECK(deltaPath);
    CHECK_FALSE(index.lastUpdateRescan);
    CHECK(index.lastUpdateTouched <= 8); // the deleted copper + the three tracks
    CHECK(index.net(QStringLiteral("NetD10_1"))->tracks == 3);
    CHECK(index.net(QStringLiteral("NetD10_1"))->pads == 2);
    CHECK(int(index.net(QStringLiteral("NetD10_1"))->objects.size()) ==
          objectsBefore - del.removed + 3);
    CHECK(index.net(QStringLiteral("NetD10_1"))->tracks != tracksBefore);
    CHECK(index.digest() != digestBefore);

    // ...and the patched index is EXACTLY the index a full rebuild produces. This
    // is the assertion that makes « vif » a fact instead of a hope.
    pcb::NetIndex fresh;
    fresh.rebuild(doc);
    CHECK(index.digest() == fresh.digest());

    // The costs, for the DEVLOG: both are measured, neither is a guess.
    WARN("S5M0PCBA1: " << int(index.nets().size()) << " nets, " << index.copperObjects
                       << " copper objects, " << index.pads << " pads; full rebuild "
                       << qint64(index.lastRebuildMicros) << " us; delta of " << rep.segments
                       << " tracks " << qint64(index.lastUpdateMicros) << " us touching "
 << index.lastUpdateTouched << " entities");
    CHECK(index.lastUpdateMicros >= 0);
    CHECK(index.lastRebuildMicros > 0);

    // An undo is a change too: the index follows the document backwards.
    REQUIRE_FALSE(doc.undo().isEmpty());
    CHECK(index.sync(doc));
    CHECK_FALSE(index.lastUpdateRescan);
    pcb::NetIndex afterUndo;
    afterUndo.rebuild(doc);
    CHECK(index.digest() == afterUndo.digest());
    CHECK(index.digest() == digestBefore);
}

TEST_CASE("netindex: the PCBROUTE command keeps the index live on a built board",
          "[pcbnetindex][pcb][cmd]")
{
    Document doc;
    doc.setPcbDesign(pcb::pcbDesignToJson(allNetsClassSet(), routingRules()));
    SelectionSet selection;
    CommandContext ctx(doc, selection);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    EntityId padA = 0, padB = 0;
    {
        OpenTx tx(doc);
        padA = addPad(doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
                      QStringLiteral("1"));
        padB = addPad(doc, Vec2d{10.0, 0.0}, 1.0, 1, QStringLiteral("SIG"),
                      QStringLiteral("U2"), QStringLiteral("2"));
        addPad(doc, Vec2d{0.0, 6.0}, 1.0, 1, QStringLiteral("VCC"), QStringLiteral("U3"),
               QStringLiteral("1"));
    }

    pcb::NetIndex index;
    index.rebuild(doc);
    REQUIRE(index.net(QStringLiteral("SIG"))->tracks == 0);
    const QString digestBefore = index.digest();

    auto r = proc.submit(QStringLiteral("PCBROUTE NET SIG"), /*strict=*/false);
    REQUIRE(r.pending);
    r = proc.provideInput(InputValue::makePoint(Vec2d{0.0, 0.0}));
    REQUIRE(r.pending);
    r = proc.provideInput(InputValue::makePoint(Vec2d{10.0, 0.0}));
    REQUIRE(r.pending);
    r = proc.provideInput(InputValue::makeFinish());
    REQUIRE(r.ok);

    // No "reindex" command anywhere: the panel's question, asked right after the
    // gesture, gets the patched answer.
    CHECK(index.sync(doc));
    CHECK_FALSE(index.lastUpdateRescan);
    CHECK(index.net(QStringLiteral("SIG"))->tracks == 1);
    CHECK(index.net(QStringLiteral("SIG"))->copper() == 1);
    CHECK(index.digest() != digestBefore);
    // The object the gesture wrote is ON the net, by id, from the reverse map.
    CHECK(index.netOf(padA) == QLatin1String("SIG"));

    pcb::NetIndex fresh;
    fresh.rebuild(doc);
    CHECK(index.digest() == fresh.digest());

    // The other net did not move: a patch that "recounted everything" would still
    // pass the digest, but this pins the claim that only the touched net changed.
    CHECK(index.net(QStringLiteral("VCC"))->tracks == 0);
    CHECK(index.net(QStringLiteral("VCC"))->pads == 1);
}

TEST_CASE("netindex: sync refuses a delta it cannot cover and says so",
          "[pcbnetindex][pcb][doc]")
{
    Document doc;
    pcb::NetIndex index;
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{0, 0}, Vec2d{1, 0}, 0.2, 1, QStringLiteral("A"));
    }
    index.rebuild(doc);
    REQUIRE(index.net(QStringLiteral("A"))->tracks == 1);

    // Overflow the change journal: 8192 entries is its cap, so a build older than
    // that is told to rescan instead of being handed a partial delta.
    {
        OpenTx tx(doc);
        for (int i = 0; i < 9000; ++i)
            addTrack(doc, Vec2d{0, double(i)}, Vec2d{1, double(i)}, 0.2, 1,
                     QStringLiteral("FLOOD"));
    }
    const bool delta = index.sync(doc);
    CHECK_FALSE(delta); // the honest answer: rebuilt, not patched
    CHECK(index.lastUpdateRescan);
    CHECK(index.net(QStringLiteral("FLOOD"))->tracks == 9000);

    pcb::NetIndex fresh;
    fresh.rebuild(doc);
    CHECK(index.digest() == fresh.digest());

    // And a delta IS available again right after the rebuild.
    {
        OpenTx tx(doc);
        addTrack(doc, Vec2d{0, -1}, Vec2d{1, -1}, 0.2, 1, QStringLiteral("A"));
    }
    CHECK(index.sync(doc));
    CHECK_FALSE(index.lastUpdateRescan);
    CHECK(index.net(QStringLiteral("A"))->tracks == 2);
}

// --------------------------------------------------- the clickable DRC list

TEST_CASE("netindex: every listed DRC violation names the objects it is about",
          "[pcbnetindex][pcb][drc]")
{
    Document doc;
    EntityId thin = 0, nearA = 0, nearB = 0;
    {
        OpenTx tx(doc);
        // A track under the minimum width: one object, one width violation.
        thin = addTrack(doc, Vec2d{0.0, 0.0}, Vec2d{5.0, 0.0}, 0.05, 1, QStringLiteral("A"));
        // Two tracks of different nets, 0.10 mm apart on the same layer: one
        // clearance pair, two objects.
        nearA = addTrack(doc, Vec2d{0.0, 2.0}, Vec2d{5.0, 2.0}, 0.25, 1, QStringLiteral("B"));
        nearB = addTrack(doc, Vec2d{0.0, 2.35}, Vec2d{5.0, 2.35}, 0.25, 1, QStringLiteral("C"));
    }
    const pcb::DrcReport rep =
        pcb::runDrc(doc, allNetsClassSet(), routingRules(/*widthMm=*/0.25, /*gapMm=*/0.2));
    REQUIRE(rep.totalViolations() > 0);
    REQUIRE(rep.violations.size() == size_t(rep.totalViolations()));

    int widthRows = 0, clearanceRows = 0;
    for (const pcb::DrcViolation& v : rep.violations) {
        // M10: a row the DRC panel can turn into a gesture names its objects, and
        // the ids are real entities of THIS document.
        CHECK(v.idA != kInvalidEntityId);
        CHECK(doc.entity(v.idA) != nullptr);
        if (v.check == QLatin1String("width")) {
            ++widthRows;
            CHECK(v.idB == kInvalidEntityId); // one object: a width is one track
            CHECK(v.idA == thin);
        } else {
            ++clearanceRows;
            CHECK(v.idB != kInvalidEntityId);
            CHECK(doc.entity(v.idB) != nullptr);
            // The pair is the pair, in either order.
            const bool pair = (v.idA == nearA && v.idB == nearB) ||
                              (v.idA == nearB && v.idB == nearA);
            CHECK(pair);
        }
    }
    CHECK(widthRows >= 1);
    CHECK(clearanceRows >= 1);

    // The text report did not move: the ids are for the LIST, and `PCBDRC` still
    // prints the lines it always printed.
    const QString text = pcb::drcToText(rep, QStringLiteral("a board"));
    CHECK(text.contains(QLatin1String("width")));
    CHECK(text.contains(QLatin1String("clearance")));
}
