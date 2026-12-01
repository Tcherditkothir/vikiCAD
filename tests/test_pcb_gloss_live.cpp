#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <map>
#include <vector>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "cmd/CommandProcessor.h"
#include "cmd/Keymap.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/Drc.h"
#include "pcb/Gloss.h"
#include "pcb/LayerTable.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

#include "PcbPourFixture.h"

// PCB-C2 — the gloss, LIVE, inside the running route (Altium's Ctrl+Shift+G, then
// Tab for the scope). docs/KEYMAP.md carried the combination as a declared GAP
// ("glossing exists as the PCBGLOSS command on committed copper, not as a live
// router setting"); this file is what turns that sentence into a measurement.
//
// The claims, each built so that it can FAIL:
//   * GLOSS inside the gesture retraces the copper THIS route has laid, and the
//     route keeps running (its net, layer and width are the same afterwards); the
//     next click lays the next hop;
//   * the corners and the total length go DOWN and the DRC stays at zero — both
//     numbers measured on the DOCUMENT, never read off the report;
//   * the gloss is its OWN journal step: ONE undo brings the copper back exactly as
//     it was drawn (digest identical), and a second undo takes the route away;
//   * Tab widens the scope in Altium's order — the copper of the gesture, then the
//     whole net on this layer, then its other layers, then back — and PROPERTIES
//     still opens the properties panel while the route runs;
//   * Escape after a gloss abandons the WHOLE route (the gloss splits the journal,
//     so this has to be done on purpose: "Escape abandons it" is a documented
//     contract and must not silently leave copper behind);
//   * every refusal is NAMED: gloss before a segment, an unknown scope word;
//   * the keymap row is IMPLEMENTED (Ctrl+Shift+G, route scope), `KEYS` says
//     "implemented" and no longer "gap", and a keymap.json seeded before this card
//     ({"status":"gap","key":""}) does not kill the key;
//   * on the real S5M0PCBA1 board: a route with two angled corners is glossed in
//     place, corners and length drop, PCBDRC is at 0 violations and one undo brings
//     back the route as drawn.
//
// The reference board lives outside the repository: that case SKIPs when the file is
// absent, it never goes red.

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
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("build")); }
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

pcb::DesignRule rule(const QString& kind, const QString& name, int priority, const QString& param,
                     const QString& value)
{
    pcb::DesignRule r;
    r.kind = kind;
    r.name = name;
    r.priority = priority;
    r.scope1 = QStringLiteral("All");
    r.scope2 = QStringLiteral("All");
    if (!param.isEmpty())
        r.params.push_back(pcb::makeRuleParam(param, value));
    return r;
}

pcb::RuleLibrary libraryWith(double widthMm, double gapMm)
{
    std::vector<pcb::DesignRule> rules;
    pcb::DesignRule width = rule(QStringLiteral("Width"), QStringLiteral("Width"), 1,
                                 QStringLiteral("MINLIMIT"), QStringLiteral("0.1mm"));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"), QStringLiteral("10mm")));
    width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFEREDWIDTH"),
                                              QString::number(widthMm, 'f', 4)
                                                  + QStringLiteral("mm")));
    rules.push_back(width);
    rules.push_back(rule(QStringLiteral("Clearance"), QStringLiteral("Clearance"), 1,
                         QStringLiteral("GAP"),
                         QString::number(gapMm, 'f', 4) + QStringLiteral("mm")));
    rules.push_back(rule(QStringLiteral("RoutingCorners"), QStringLiteral("RoutingCorners"), 1,
                         QStringLiteral("CORNERSTYLE"), QStringLiteral("45-Degree")));
    pcb::RuleSet s;
    s.name = QStringLiteral("board");
    s.priority = 1;
    s.applied = true;
    s.source = QStringLiteral("test");
    s.rules.rules = std::move(rules);
    pcb::RuleLibrary lib;
    REQUIRE(lib.add(s));
    return lib;
}

// One straight track of the board, as the assertions read it.
struct TrackView {
    Vec2d a, b;
    double width = 0.0;
    int layer = 0;
};

std::vector<TrackView> tracksOf(const Document& doc, const QString& net, int layer = 0)
{
    std::vector<TrackView> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (!net.isEmpty() && x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        const int l = x.value(QStringLiteral("pcb.layer")).toInt(0);
        if (layer != 0 && l != layer)
            continue;
        const auto* p = dynamic_cast<const PolylineEntity*>(e);
        if (!p || p->vertices().size() != 2)
            continue;
        out.push_back(TrackView{p->vertices()[0].pos, p->vertices()[1].pos,
                                p->width() > 0.0 ? p->width() : 0.0, l});
    }
    return out;
}

double totalLength(const std::vector<TrackView>& tracks)
{
    double mm = 0.0;
    for (const TrackView& t : tracks)
        mm += (t.b - t.a).length();
    return mm;
}

// Corners and collinear joints, counted from the GEOMETRY (not from a report): a
// node where exactly two segments of the same net/layer/width meet bends (> 1°) or
// is a fake corner (>= 179°).
struct Nodes {
    int corners = 0;
    int joints = 0;
};

qint64 nodeKey(const Vec2d& p)
{
    return static_cast<qint64>(std::llround(p.x * 10000.0)) * 1000000LL
           + static_cast<qint64>(std::llround(p.y * 10000.0));
}

Nodes countNodes(const std::vector<TrackView>& tracks)
{
    std::map<qint64, std::vector<size_t>> inc;
    for (size_t i = 0; i < tracks.size(); ++i) {
        inc[nodeKey(tracks[i].a)].push_back(i);
        inc[nodeKey(tracks[i].b)].push_back(i);
    }
    Nodes n;
    for (const auto& [key, idx] : inc) {
        (void)key;
        if (idx.size() != 2)
            continue;
        const TrackView& t1 = tracks[idx[0]];
        const TrackView& t2 = tracks[idx[1]];
        if (t1.layer != t2.layer || std::abs(t1.width - t2.width) > 1e-9)
            continue;
        // The SHARED node: the endpoint the two tracks have in common.
        const auto same = [](const Vec2d& a, const Vec2d& b) { return (a - b).lengthSq() < 1e-12; };
        Vec2d node;
        if (same(t1.a, t2.a) || same(t1.a, t2.b))
            node = t1.a;
        else
            node = t1.b;
        const Vec2d far1 = same(t1.a, node) ? t1.b : t1.a;
        const Vec2d far2 = same(t2.a, node) ? t2.b : t2.a;
        const Vec2d u = (far1 - node).normalized();
        const Vec2d v = (far2 - node).normalized();
        const double dot = std::max(-1.0, std::min(1.0, u.x * v.x + u.y * v.y));
        const double ang = std::acos(dot) * 180.0 / 3.14159265358979323846;
        if (ang <= 1.0)
            continue;
        if (ang >= 179.0)
            ++n.joints;
        else
            ++n.corners;
    }
    return n;
}

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Rig() { registerBuiltinCommands(processor); }
    CommandProcessor::Result run(const QString& line, bool strict = false)
    {
        return processor.submit(line, strict);
    }
    CommandProcessor::Result feed(const InputValue& v) { return processor.provideInput(v); }
    QString log() const
    {
        return QStringList(ctx.messages().begin(), ctx.messages().end())
            .join(QLatin1Char('\n'));
    }
    bool said(const QString& needle) const
    {
        for (const QString& m : ctx.messages())
            if (m.contains(needle))
                return true;
        return false;
    }
};

// The board every gesture case runs on: two pads of one net, a free corridor.
// The route drawn by the cases is (0,0) → (6,0) → (6.6,0.6) → (10,0.6) in Altium's
// 90° corner mode, i.e. four segments with one collinear joint and TWO real corners.
void buildCorridorBoard(Document& doc)
{
    const pcb::NetClassSet classes = allNetsClassSet();
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, libraryWith(0.25, 0.2)));
    OpenTx tx(doc);
    addRectPad(doc, Vec2d{0.0, 0.0}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U1"),
               QStringLiteral("1"));
    addRectPad(doc, Vec2d{10.0, 0.6}, 1.0, 1, QStringLiteral("SIG"), QStringLiteral("U2"),
               QStringLiteral("1"));
}

QString drawRoute(Rig& rig)
{
    // The options are consumed on the same line, so the command is already at the
    // "Start point" prompt (no blank options line is needed — that one would be a
    // Finish at the point prompt).
    auto r = rig.run(QStringLiteral("PCBROUTE ANGLE 90"));
    REQUIRE(r.pending);
    r = rig.feed(InputValue::makePoint(Vec2d{0.0, 0.0}));
    REQUIRE(r.pending);
    r = rig.feed(InputValue::makePoint(Vec2d{6.0, 0.0}));
    REQUIRE(r.pending);
    r = rig.feed(InputValue::makePoint(Vec2d{6.6, 0.6}));
    REQUIRE(r.pending);
    r = rig.feed(InputValue::makePoint(Vec2d{10.0, 0.6}));
    REQUIRE(r.pending);
    return rig.log();
}

} // namespace

// ------------------------------------------------------- the gesture, in place

TEST_CASE("live gloss: Ctrl+Shift+G retraces the copper of the running route", "[pcb][c2]")
{
    Rig rig;
    buildCorridorBoard(rig.doc);
    const QString before = queryjson::documentDigest(rig.doc);

    drawRoute(rig);
    const std::vector<TrackView> drawn = tracksOf(rig.doc, QStringLiteral("SIG"), 1);
    REQUIRE(drawn.size() == 4);
    const Nodes drawnNodes = countNodes(drawn);
    const double drawnLength = totalLength(drawn);
    CHECK(drawnNodes.corners == 2);
    CHECK(drawnNodes.joints == 1);
    const QString digestDrawn = queryjson::documentDigest(rig.doc);

    // The key, exactly as the canvas feeds it: GLOSS then NEXT (one keystroke).
    rig.ctx.clearMessages();
    auto r = rig.feed(InputValue::makeKeyword(QStringLiteral("GLOSS")));
    CHECK(r.pending); // the scope prompt, the route is NOT interrupted
    CHECK(r.prompt.contains(QLatin1String("Gloss scope")));
    r = rig.feed(InputValue::makeText(QStringLiteral("NEXT")));
    REQUIRE(r.pending);
    const QString report = rig.log();
    INFO(report.toStdString());

    // What the gloss DID, measured on the document.
    const std::vector<TrackView> glossed = tracksOf(rig.doc, QStringLiteral("SIG"), 1);
    const Nodes glossedNodes = countNodes(glossed);
    const double glossedLength = totalLength(glossed);
    CHECK(glossed.size() < drawn.size());
    CHECK(glossedNodes.corners < drawnNodes.corners);
    CHECK(glossedLength < drawnLength);
    CHECK(glossed.size() == 1); // the corridor collapses into one straight run
    CHECK(glossedNodes.corners == 0);

    // The guardrail, on the board's own rules.
    CHECK(report.contains(QLatin1String("the gloss introduced no DRC violation")));
    CHECK(rig.said(QLatin1String("the route is STILL RUNNING")));
    CHECK(r.prompt.contains(QLatin1String("gloss ROUTE (Tab widens)")));
    CHECK_FALSE(rig.doc.inTransaction()); // the route is alive, its copper is journaled

    // ---- the route KEEPS RUNNING: the next click lays the next hop of the same net
    r = rig.feed(InputValue::makePoint(Vec2d{12.0, 0.6}));
    REQUIRE(r.pending);
    const std::vector<TrackView> continued = tracksOf(rig.doc, QStringLiteral("SIG"), 1);
    CHECK(continued.size() == 2);
    CHECK(std::abs(totalLength(continued) - (glossedLength + 2.0)) < 1e-6);
    for (const TrackView& t : continued)
        CHECK(t.layer == 1);
    r = rig.feed(InputValue::makeFinish());
    CHECK_FALSE(r.pending);

    // ---- ONE undo brings back the copper as it was DRAWN (the card's criterion)
    CHECK_FALSE(rig.doc.undo().isEmpty()); // the hop laid after the gloss
    CHECK(queryjson::documentDigest(rig.doc) != digestDrawn);
    CHECK_FALSE(rig.doc.undo().isEmpty()); // the gloss itself
    CHECK(queryjson::documentDigest(rig.doc) == digestDrawn);
    const Nodes back = countNodes(tracksOf(rig.doc, QStringLiteral("SIG"), 1));
    CHECK(back.corners == 2);
    CHECK(back.joints == 1);
    // ... and a third undo takes the whole route away.
    CHECK_FALSE(rig.doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(rig.doc) == before);
}

TEST_CASE("live gloss: Altium's Tab widens the scope, net then layers, route still running",
          "[pcb][c2]")
{
    Rig rig;
    buildCorridorBoard(rig.doc);
    {
        OpenTx tx(rig.doc);
        // A bend of the SAME net, far from the route, on the top layer...
        addTrack(rig.doc, Vec2d{20.0, 0.0}, Vec2d{24.0, 0.0}, 0.25, 1, QStringLiteral("SIG"));
        addTrack(rig.doc, Vec2d{24.0, 0.0}, Vec2d{24.6, 0.6}, 0.25, 1, QStringLiteral("SIG"));
        addTrack(rig.doc, Vec2d{24.6, 0.6}, Vec2d{28.0, 0.6}, 0.25, 1, QStringLiteral("SIG"));
        // ... and one on the bottom layer, which only the LAYERS scope may touch.
        addTrack(rig.doc, Vec2d{20.0, 10.0}, Vec2d{24.0, 10.0}, 0.25, 32, QStringLiteral("SIG"));
        addTrack(rig.doc, Vec2d{24.0, 10.0}, Vec2d{24.6, 10.6}, 0.25, 32, QStringLiteral("SIG"));
        addTrack(rig.doc, Vec2d{24.6, 10.6}, Vec2d{28.0, 10.6}, 0.25, 32, QStringLiteral("SIG"));
    }
    drawRoute(rig);

    REQUIRE(tracksOf(rig.doc, QStringLiteral("SIG"), 1).size() == 7);
    REQUIRE(tracksOf(rig.doc, QStringLiteral("SIG"), 32).size() == 3);

    // Ctrl+Shift+G: the copper of THIS gesture only.
    auto r = rig.feed(InputValue::makeKeyword(QStringLiteral("GLOSS")));
    r = rig.feed(InputValue::makeText(QStringLiteral("NEXT")));
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("gloss ROUTE (Tab widens)")));
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG"), 1).size() == 4); // route gone from 4 to 1
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG"), 32).size() == 3); // other layer untouched

    // Tab #1: the whole NET on this layer — the far bend is retraced too.
    r = rig.feed(InputValue::makeKeyword(QStringLiteral("PROPS")));
    REQUIRE(r.pending);
    INFO(rig.log().toStdString());
    CHECK(r.prompt.contains(QLatin1String("gloss NET (Tab widens)")));
    CHECK(rig.said(QLatin1String("the whole net SIG on layer 1")));
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG"), 1).size() == 2); // route + far bend
    CHECK(countNodes(tracksOf(rig.doc, QStringLiteral("SIG"), 1)).corners == 0);
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG"), 32).size() == 3);

    // Tab #2: its other layers.
    r = rig.feed(InputValue::makeKeyword(QStringLiteral("PROPS")));
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("gloss LAYERS (Tab widens)")));
    CHECK(rig.said(QLatin1String("the whole net SIG on every layer")));
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG"), 32).size() == 1);
    CHECK(countNodes(tracksOf(rig.doc, QStringLiteral("SIG"), 32)).corners == 0);

    // Tab #3: back to the copper of the gesture.
    r = rig.feed(InputValue::makeKeyword(QStringLiteral("PROPS")));
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("gloss ROUTE (Tab widens)")));

    // PROPERTIES still opens the panel while the route runs (the documented escape
    // hatch from the overloaded Tab).
    r = rig.feed(InputValue::makeKeyword(QStringLiteral("PROPERTIES")));
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("WIDTH <mm>|MIN|PREF|MAX|NEXT")));
    r = rig.feed(InputValue::makeFinish()); // blank = keep the route going
    REQUIRE(r.pending);
    CHECK(r.prompt.contains(QLatin1String("Next point")));

    // And the route is still laying copper after all that.
    r = rig.feed(InputValue::makePoint(Vec2d{12.0, 0.6}));
    REQUIRE(r.pending);
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG"), 1).size() == 3);
    rig.feed(InputValue::makeFinish());
}

TEST_CASE("live gloss: refusals are NAMED and the route survives them", "[pcb][c2]")
{
    Rig rig;
    buildCorridorBoard(rig.doc);
    const int depthAtStart = rig.doc.undoDepth(); // the board's own build step is already there
    auto r = rig.run(QStringLiteral("PCBROUTE ANGLE 90"));
    REQUIRE(r.pending);
    r = rig.feed(InputValue::makePoint(Vec2d{0.0, 0.0}));
    REQUIRE(r.pending);

    // No segment laid yet: the gloss says so instead of doing something surprising.
    r = rig.feed(InputValue::makeKeyword(QStringLiteral("GLOSS")));
    r = rig.feed(InputValue::makeText(QStringLiteral("NEXT")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("nothing has been laid yet")));
    CHECK_FALSE(rig.doc.inTransaction());
    CHECK(rig.doc.undoDepth() == depthAtStart);

    // A word that is not a scope is refused by name and nothing is glossed.
    r = rig.feed(InputValue::makePoint(Vec2d{6.0, 0.0}));
    REQUIRE(r.pending);
    const QString digest = queryjson::documentDigest(rig.doc);
    r = rig.feed(InputValue::makeKeyword(QStringLiteral("GLOSS")));
    r = rig.feed(InputValue::makeText(QStringLiteral("SIDEWAYS")));
    REQUIRE(r.pending);
    CHECK(rig.said(QLatin1String("is not ROUTE, NET, LAYERS or NEXT")));
    CHECK(queryjson::documentDigest(rig.doc) == digest);
    // The step the route had opened is still open: the gesture never stopped.
    CHECK(rig.doc.inTransaction());
    rig.processor.cancelActive();
}

TEST_CASE("live gloss: Escape still abandons the WHOLE route after a gloss", "[pcb][c2]")
{
    Rig rig;
    buildCorridorBoard(rig.doc);
    const QString before = queryjson::documentDigest(rig.doc);
    const int depth = rig.doc.undoDepth();
    drawRoute(rig);
    auto r = rig.feed(InputValue::makeKeyword(QStringLiteral("GLOSS")));
    r = rig.feed(InputValue::makeText(QStringLiteral("NEXT")));
    REQUIRE(r.pending);
    REQUIRE(queryjson::documentDigest(rig.doc) != before);

    rig.ctx.clearMessages();
    rig.processor.cancelActive(); // Escape
    INFO(rig.log().toStdString());
    CHECK(queryjson::documentDigest(rig.doc) == before);
    CHECK(rig.doc.undoDepth() == depth);
    // The abandoned steps are UNDONE, not erased: REDO replays them until the next
    // command commits (and clears the branch). What must not happen — and does not —
    // is copper left on the board by a cancelled route.
    CHECK(tracksOf(rig.doc, QStringLiteral("SIG"), 1).empty());
}

// ----------------------------------------------------------------- the keymap

TEST_CASE("live gloss: Ctrl+Shift+G is a WORKING route row, not a declared gap", "[pcb][c2][keymap]")
{
    const Keymap map = Keymap::builtin();
    const KeyBinding* b = map.find(QStringLiteral("pcb.route.gloss"));
    REQUIRE(b);
    CHECK(b->status == KeyStatus::Implemented);
    CHECK(b->chord == QLatin1String("Ctrl+Shift+G"));
    CHECK(b->scope == KeyScope::Route);
    CHECK(b->altiumChord == QLatin1String("Ctrl+Shift+G"));
    CHECK(b->source.contains(QLatin1String("https://www.altium.com/documentation/")));
    CHECK_FALSE(b->note.isEmpty());
    // It is no longer in the "Altium has them, vikiCAD does not" list.
    CHECK(map.gapCount() >= 8); // the écarts are still there, one fewer
    for (const KeyBinding& row : map.bindings())
        if (row.action == QLatin1String("pcb.route.gloss"))
            CHECK(row.status != KeyStatus::Gap);
}

TEST_CASE("live gloss: KEYS reports the row as implemented, and an old gap entry does not kill it",
          "[pcb][c2][keymap][cmd]")
{
    // A keymap.json SEEDED before PCB-C2 says {"status":"gap","key":""} for this row.
    // The shipped table now implements it: that entry is the table's own past, not a
    // request to unbind (the PCB-C1 rule, and the trap this card would fall into).
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("keymap.json"));
    {
        QJsonObject root;
        root.insert(QStringLiteral("version"), 2);
        QJsonArray bindings;
        QJsonObject stale;
        stale.insert(QStringLiteral("action"), QStringLiteral("pcb.route.gloss"));
        stale.insert(QStringLiteral("key"), QString());
        stale.insert(QStringLiteral("status"), QStringLiteral("gap"));
        bindings.append(stale);
        QJsonObject refused; // ... and a real unbind still wins
        refused.insert(QStringLiteral("action"), QStringLiteral("pcb.route.conflict"));
        refused.insert(QStringLiteral("key"), QString());
        bindings.append(refused);
        root.insert(QStringLiteral("bindings"), bindings);
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(root).toJson());
    }
    Keymap::setActivePath(path);
    CHECK(Keymap::active().find(QStringLiteral("pcb.route.gloss"))->chord
          == QLatin1String("Ctrl+Shift+G"));
    CHECK(Keymap::active().find(QStringLiteral("pcb.route.conflict"))->chord.isEmpty());
    CHECK(Keymap::active().issues().empty());

    Document doc;
    SelectionSet selection;
    CommandContext ctx(doc, selection);
    CommandProcessor processor(ctx);
    registerBuiltinCommands(processor);
    const auto r = processor.submit(QStringLiteral("KEYS pcb.route.gloss"), true);
    CHECK(r.ok);
    QStringList lines;
    for (const QString& m : ctx.messages())
        lines << m;
    const QString said = lines.join(QLatin1Char('\n'));
    INFO(said.toStdString());
    CHECK(said.contains(QLatin1String("Ctrl+Shift+G")));
    CHECK(said.contains(QLatin1String("status    : implemented")));
    CHECK_FALSE(said.contains(QLatin1String("status    : gap")));
    CHECK(said.contains(QLatin1String("routing gesture only")));

    // The whole table no longer prints the row as a GAP.
    ctx.clearMessages();
    REQUIRE(processor.submit(QStringLiteral("KEYS"), true).ok);
    bool gapLine = false;
    for (const QString& m : ctx.messages())
        if (m.contains(QLatin1String("pcb.route.gloss")) && m.contains(QLatin1String("GAP —")))
            gapLine = true;
    CHECK_FALSE(gapLine);

    Keymap::setActivePath(QString());
}

// ------------------------------------------------------------- the real board

TEST_CASE("live gloss on S5M0PCBA1: corners and length drop, DRC 0, one undo brings the route back",
          "[pcb][c2][board]")
{
    if (!haveBoard("S5M0PCBA1"))
        SKIP("reference board absent: /home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc");

    PcbDocImportResult imp = importPcbDoc(pcbRef("S5M0PCBA1"));
    REQUIRE(imp.ok);
    REQUIRE(imp.document);
    Document& doc = *imp.document; // the design model travels with it
    REQUIRE_FALSE(doc.pcbDesign().isEmpty());

    // PCB-POURS-B — the file's GND fill IS copper for PCBDRC now (PcbPourFixture.h):
    // this case proves the live gloss gesture mechanism, so the pours leave the fixture first.
    REQUIRE(removePours(doc) > 0);

    SelectionSet selection;
    CommandContext ctx(doc, selection);
    CommandProcessor processor(ctx);
    registerBuiltinCommands(processor);
    const auto feed = [&processor](const InputValue& v) { return processor.provideInput(v); };
    const auto said = [&ctx](const QString& needle) {
        for (const QString& m : ctx.messages())
            if (m.contains(needle))
                return true;
        return false;
    };
    const auto log = [&ctx] {
        return QStringList(ctx.messages().begin(), ctx.messages().end())
            .join(QLatin1Char('\n'));
    };

    // The net E3 and E6 already proved a free corridor on, emptied of its old copper
    // so the route below is the only one: the case must measure the gloss, not a
    // pre-existing route.
    REQUIRE(processor.submit(QStringLiteral("PCBTRACKDEL NET NetD10_1"), true).ok);
    const QString before = queryjson::documentDigest(doc);

    // Two 90° bends through the proven corridor: A (pad D10.1) → 1 mm below → the L
    // that lands on pad R114.1. Four segments, two real corners, one collinear joint.
    auto r = processor.submit(QStringLiteral("PCBROUTE ANGLE 90"), false);
    REQUIRE(r.pending);
    r = feed(InputValue::makePoint(Vec2d{137.795, 56.2}));
    REQUIRE(r.pending);
    r = feed(InputValue::makePoint(Vec2d{137.795, 54.0}));
    REQUIRE(r.pending);
    r = feed(InputValue::makePoint(Vec2d{137.795, 53.0}));
    REQUIRE(r.pending);
    r = feed(InputValue::makePoint(Vec2d{137.300, 52.15}));
    REQUIRE(r.pending);
    INFO(log().toStdString());

    const std::vector<TrackView> drawn = tracksOf(doc, QStringLiteral("NetD10_1"), 1);
    REQUIRE(drawn.size() == 4);
    const Nodes drawnNodes = countNodes(drawn);
    const double drawnLength = totalLength(drawn);
    CHECK(drawnNodes.corners == 2);
    CHECK(drawnNodes.joints == 1);
    const QString digestDrawn = queryjson::documentDigest(doc);

    ctx.clearMessages();
    r = feed(InputValue::makeKeyword(QStringLiteral("GLOSS")));
    r = feed(InputValue::makeText(QStringLiteral("NEXT")));
    REQUIRE(r.pending);
    const QString report = log();
    INFO(report.toStdString());

    const std::vector<TrackView> glossed = tracksOf(doc, QStringLiteral("NetD10_1"), 1);
    const Nodes glossedNodes = countNodes(glossed);
    const double glossedLength = totalLength(glossed);
    CHECK(glossedNodes.corners < drawnNodes.corners);
    CHECK(glossedLength < drawnLength);
    CHECK(report.contains(QLatin1String("corners     ")));
    CHECK(report.contains(QLatin1String("the gloss introduced no DRC violation")));
    CHECK(said(QStringLiteral("the route is STILL RUNNING")));

    // The guardrail on the REAL board, through the board's own design model.
    pcb::NetClassSet classes = imp.classSet;
    pcb::RuleLibrary lib = imp.ruleLibrary;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
    const pcb::DrcReport drc = pcb::runDrc(doc, classes, lib, matrix);
    INFO(pcb::drcToText(drc, QStringLiteral("S5M0PCBA1 after the live gloss")).toStdString());
    CHECK(drc.totalViolations() == 0);
    CHECK(drc.clearanceViolations == 0);

    // The route ends, and ONE undo brings back the copper as it was drawn.
    r = feed(InputValue::makeFinish());
    CHECK_FALSE(r.pending);
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == digestDrawn);
    CHECK(countNodes(tracksOf(doc, QStringLiteral("NetD10_1"), 1)).corners == 2);
    // A second undo takes the route away entirely.
    CHECK_FALSE(doc.undo().isEmpty());
    CHECK(queryjson::documentDigest(doc) == before);
}
