#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

#include <QCryptographicHash>

#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "pcb/RuleEdit.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"
#include "solid/SolidOps.h"

#include "PcbPourFixture.h"

// PCB-UX3 (card t_87f15fd5) — ONE USER GESTURE, ONE Ctrl+Z, MEASURED ON THE BOARD
// THE PRACTITIONER USES.
//
// The card comes from a hand measurement: on `S5M0PCBA1`, routing four nets cost
// EIGHT Ctrl+Z, twice the count the PCB-B1 contract (`t_6ffe1189`: one editing
// command = one journal step) predicts. Two explanations fit the number, and only
// one of them is true:
//
//   * every net costs two journal steps — then the SECOND step has a name, and the
//     journal says which write it is (a delete, a gloss, a via, a re-route);
//   * a parasite step slips in between the four routes.
//
// This file answers with the journal itself, never with an opinion: it runs the
// REAL CommandProcessor on the REAL board and, after each scenario, pops the
// journal one step at a time, recording the name of every step and the digest the
// document lands on. A scenario that is one gesture and reads `undo 4` for four
// nets is green; a scenario that reads `undo 8` prints the eight names.
//
// The board lives outside the repository: every case here SKIPs when the file is
// absent, and never goes red for a missing reference kit.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

// The same identity tests/test_undo_gesture.cpp measures: entities in draw order
// PLUS the two document-level objects a Change::Design can carry. `documentDigest`
// alone ignores the design model, which would make a rule edit invisible.
QString stateDigest(const Document& doc)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(queryjson::documentDigest(doc).toLatin1());
    hash.addData(pcb::designHash(doc.pcbDesign()).toLatin1());
    // Components6 is a QJsonObject; its compact serialisation is stable (Qt sorts keys).
    hash.addData(QJsonDocument(doc.pcbComponents()).toJson(QJsonDocument::Compact));
    return QString::fromLatin1(hash.result().toHex());
}

// A board, the ONE command processor, and the messages it printed. The import
// OWNS the document: `PCBDocImportResult` carries it by unique_ptr and it must
// outlive every pointer taken from it (PCB-RT1's SIGSEGV).
struct BoardRig {
    PcbDocImportResult imp;
    Document* doc = nullptr;
    SelectionSet selection;
    std::unique_ptr<CommandContext> ctx;
    std::unique_ptr<CommandProcessor> proc;

    explicit BoardRig(const char* board = "S5M0PCBA1")
    {
        imp = importPcbDoc(pcbRef(board));
        if (!imp.ok || !imp.document)
            return;
        doc = imp.document.get();
        ctx = std::make_unique<CommandContext>(*doc, selection);
        proc = std::make_unique<CommandProcessor>(*ctx);
        registerBuiltinCommands(*proc);
    }

    bool ok() const { return doc != nullptr; }

    bool submit(const QString& line, bool strict = true)
    {
        return proc->submit(line, strict).ok;
    }

    QString text() const
    {
        QStringList lines;
        for (const QString& m : ctx->messages())
            lines.push_back(m);
        return lines.join(QLatin1Char('\n'));
    }
};

// Every pad centre of one net, in draw order — never a hard-coded coordinate.
std::vector<Vec2d> padCentres(const Document& doc, const QString& net)
{
    std::vector<Vec2d> centres;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        centres.push_back(e->bounds().center());
    }
    return centres;
}

// How many entities carry a `pcb.role` tag — what a row uses to prove a step did
// the work it claims (the via row: one barrel more, one step).
int countRole(const Document& doc, const QString& role)
{
    int n = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("pcb.role")).toString() == role)
            ++n;
    }
    return n;
}

// The same count, for ONE net: the per-net proof that a Ctrl+Z gave back exactly
// one net's copper.
int countRoleNet(const Document& doc, const QString& role, const QString& net)
{
    int n = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() == role
            && x.value(QStringLiteral("pcb.net")).toString() == net)
            ++n;
    }
    return n;
}

// The two pads of a net that are farthest apart: the link a router would draw.
bool linkOf(const Document& doc, const QString& net, Vec2d& a, Vec2d& b)
{
    const std::vector<Vec2d> c = padCentres(doc, net);
    double best = -1.0;
    for (size_t i = 0; i < c.size(); ++i)
        for (size_t j = i + 1; j < c.size(); ++j) {
            const double d = (c[j] - c[i]).length();
            if (d > best) {
                best = d;
                a = c[i];
                b = c[j];
            }
        }
    return best > 0.0;
}

QString pointToken(const Vec2d& p)
{
    return QStringLiteral("%1,%2").arg(p.x, 0, 'f', 4).arg(p.y, 0, 'f', 4);
}

// One scenario's measurement. `undos` / `redos` are COUNTED, and `steps` carries
// the NAME of every journal entry popped — which step is the parasite is a fact of
// the journal, not a reading of the code.
struct Measure {
    QString name;
    int depthBefore = 0; // journal depth before the scenario
    int depthAfter = 0;  // ... and after: the STEPS THE SCENARIO PUSHED
    int undos = -1;
    int redos = -1;
    bool moved = false;
    QStringList steps;
    QString detail; // per-net trace: which command pushed which step, and why not
    QStringList trail; // depth + digest at every undo / redo: the journal's own story
    QString note;
};

Measure measure(BoardRig& rig, const QString& name, const std::function<void(BoardRig&)>& act,
                int cap = 32)
{
    REQUIRE(rig.ok());
    Document& doc = *rig.doc;
    const QString before = stateDigest(doc);
    const int depth0 = doc.undoDepth();

    act(rig);
    REQUIRE_FALSE(doc.inTransaction()); // a leaked transaction disables undo

    const QString after = stateDigest(doc);

    Measure m;
    m.name = name;
    m.depthBefore = depth0;
    m.depthAfter = doc.undoDepth();
    m.moved = (after != before);
    m.undos = 0;

    while (m.undos < cap) {
        const QString step = doc.undo();
        if (step.isEmpty())
            break;
        m.steps << step;
        ++m.undos;
        m.trail << QStringLiteral("u%1:%2").arg(m.undos).arg(stateDigest(doc).left(6));
        if (stateDigest(doc) == before)
            break;
    }
    if (stateDigest(doc) != before) {
        m.undos = -1;
        m.steps << QStringLiteral("(never back to the initial digest)");
        m.note = rig.text().right(600);
        return m;
    }
    m.note += QStringLiteral("[after undo: depth %1, %2 step name(s)] ")
                  .arg(doc.undoDepth())
                  .arg(m.steps.size());
    m.redos = 0;
    while (m.redos < cap) {
        if (doc.redo().isEmpty())
            break;
        ++m.redos;
        m.trail << QStringLiteral("r%1:%2").arg(m.redos).arg(stateDigest(doc).left(6));
        if (stateDigest(doc) == after)
            break;
    }
    m.note += QStringLiteral("[before %1, after %2]").arg(before.left(6), after.left(6));
    if (stateDigest(doc) != after) {
        m.redos = -1;
        m.note += QStringLiteral("REDO never got back to the scenario's digest; ");
    }
    return m;
}

QString tableText(const std::vector<Measure>& rows)
{
    QStringList out;
    for (const Measure& m : rows) {
        QString line;
        line += m.name;
        line += QStringLiteral(" | journal +") + QString::number(m.depthAfter - m.depthBefore);
        line += QStringLiteral(" (depth ") + QString::number(m.depthBefore) + QStringLiteral(" -> ")
                + QString::number(m.depthAfter) + QLatin1Char(')');
        line += QStringLiteral(" | undo ") + QString::number(m.undos);
        line += QStringLiteral(" | redo ") + QString::number(m.redos);
        line += QStringLiteral(" | steps recorded ") + QString::number(m.steps.size());
        line += QStringLiteral(" | moved ") + (m.moved ? QStringLiteral("yes") : QStringLiteral("NO"));
        line += QStringLiteral(" | steps: ")
                + (m.steps.isEmpty() ? QStringLiteral("(none)")
                                     : m.steps.join(QStringLiteral(" > ")));
        if (!m.detail.isEmpty())
            line += QStringLiteral(" | detail: ") + m.detail;
        if (!m.trail.isEmpty())
            line += QStringLiteral(" | trail: ") + m.trail.join(QStringLiteral(" "));
        if (!m.note.isEmpty())
            line += QStringLiteral(" | ") + m.note;
        out << line;
    }
    return out.join(QLatin1Char('\n'));
}

} // namespace

// ---------------------------------------------------------------------------
// THE MEASUREMENT — the diagnostic deliverable of the card.
// ---------------------------------------------------------------------------

namespace {

const QStringList& fourNets()
{
    static const QStringList nets{QStringLiteral("NetD10_1"), QStringLiteral("NetD10_2"),
                                  QStringLiteral("NetD10_3"), QStringLiteral("NetD10_4")};
    return nets;
}

// The last refusal the command printed — the reason a route wrote nothing. Read
// from the command's own messages, never guessed.
QString lastFailure(const BoardRig& r)
{
    QString found;
    for (const QString& line : r.text().split(QLatin1Char('\n'))) {
        if (line.contains(QLatin1String("refused")) || line.contains(QLatin1String("not laid"))
            || line.contains(QLatin1String("nothing was written"))
            || line.contains(QLatin1String("no net")))
            found = line.trimmed();
    }
    return found;
}

// One net, one gesture: `deleteFirst` reproduces the re-route (take the old copper
// away, draw the new), which is what a practitioner does to a net the file already
// routed. Returns the per-net journal trace — the number that names the second step.
QString routeNets(BoardRig& r, bool deleteFirst, bool interactive,
                  const QString& options = QString())
{
    QStringList trace;
    for (const QString& net : fourNets()) {
        QString note;
        if (deleteFirst) {
            const int d = r.doc->undoDepth();
            r.submit(QStringLiteral("PCBTRACKDEL NET %1").arg(net));
            note += QStringLiteral("unroute+%1 ").arg(r.doc->undoDepth() - d);
        }
        Vec2d a, b;
        if (!linkOf(*r.doc, net, a, b)) {
            trace << net + QStringLiteral(": no pad pair on the board");
            continue;
        }
        const int d = r.doc->undoDepth();
        if (interactive) {
            r.submit(QStringLiteral("PCBROUTE NET %1 %2").arg(net, options), false);
            r.proc->provideInput(InputValue::makePoint(a));
            r.proc->provideInput(InputValue::makePoint(b));
            r.proc->provideInput(InputValue::makeFinish());
        } else {
            r.submit(QStringLiteral("PCBROUTE NET %1 %2 %3 %4")
                         .arg(net, options, pointToken(a), pointToken(b)));
        }
        const int laid = r.doc->undoDepth() - d;
        note += QStringLiteral("route+%1").arg(laid);
        if (laid == 0)
            note += QStringLiteral(" (") + lastFailure(r) + QLatin1Char(')');
        trace << net + QStringLiteral(": ") + note;
    }
    return trace.join(QStringLiteral(" ; "));
}

} // namespace

TEST_CASE("PCB-UX3 measure: four nets routed, counted by the journal", "[.proof][pcb][undo]")
{
    if (!QFileInfo::exists(pcbRef("S5M0PCBA1")))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");

    std::vector<Measure> rows;
    QString detail;

    // (1) One line per net: the CLI/IPC face of the routing gesture.
    {
        BoardRig rig;
        Measure m = measure(rig, QStringLiteral("4 x PCBROUTE (one line per net)"),
                            [&detail](BoardRig& r) { detail = routeNets(r, false, false); });
        m.detail = detail;
        rows.push_back(m);
    }

    // (2) The same four routes, click by click, Enter to end: the canvas gesture.
    {
        BoardRig rig;
        Measure m = measure(rig, QStringLiteral("4 x PCBROUTE (interactive, click/Enter)"),
                            [&detail](BoardRig& r) { detail = routeNets(r, false, true); });
        m.detail = detail;
        rows.push_back(m);
    }

    // (3) Re-routing a net that already HAS copper: the practitioner's own
    // gesture — take the old route away, draw the new one. Two commands, no
    // grouping, which is what the GUI does today.
    {
        BoardRig rig;
        Measure m = measure(rig, QStringLiteral("4 x [PCBTRACKDEL NET + PCBROUTE]"),
                            [&detail](BoardRig& r) { detail = routeNets(r, true, false); });
        m.detail = detail;
        rows.push_back(m);
    }

    // (3b) The same re-route, with the router allowed to CROSS (PCB-RT1) so the
    // fourth net's redraw lands instead of being refused: this is the row that lands
    // exactly on the practitioner's number — FOUR re-routes, EIGHT steps, and the
    // journal names them `PCBTRACKDEL` interleaved with `PCBROUTE`.
    {
        BoardRig rig;
        REQUIRE(rig.ok());
        removePours(*rig.doc);
        Measure m = measure(rig, QStringLiteral("4 x [PCBTRACKDEL NET + PCBROUTE CROSS]"),
                            [&detail](BoardRig& r) {
                                detail = routeNets(r, true, false,
                                                   QStringLiteral("CONFLICT CROSS"));
                            });
        m.detail = detail;
        rows.push_back(m);
    }

    // (3c) THE PRACTITIONER'S NUMBER: four nets, each re-routed as ONE intent —
    // unroute, then draw. NetD10_3 is the one Altium itself crossed with a via, so
    // its redraw dives through one (layer 32) instead of being refused; that is the
    // route the file carries, not an invention. Four re-routes must cost EIGHT
    // steps, and the journal must name them two per net.
    {
        BoardRig rig;
        REQUIRE(rig.ok());
        removePours(*rig.doc);
        Measure m = measure(rig,
                            QStringLiteral("4 x [PCBTRACKDEL NET + PCBROUTE] (the practitioner's 8)"),
                            [&detail](BoardRig& r) {
                                QStringList trace;
                                for (const QString& net : fourNets()) {
                                    const int d = r.doc->undoDepth();
                                    r.submit(QStringLiteral("PCBTRACKDEL NET %1").arg(net));
                                    Vec2d a, b;
                                    if (!linkOf(*r.doc, net, a, b)) {
                                        trace << net + QStringLiteral(": no pad pair");
                                        continue;
                                    }
                                    if (net == QLatin1String("NetD10_3")) {
                                        // the via the file's own route uses
                                        r.submit(QStringLiteral("PCBROUTE NET %1").arg(net),
                                                 false);
                                        r.proc->provideInput(InputValue::makePoint(a));
                                        r.proc->provideInput(
                                            InputValue::makePoint(Vec2d{a.x, a.y + 1.0}));
                                        r.proc->provideInput(
                                            InputValue::makeKeyword(QStringLiteral("VIA")));
                                        r.proc->provideInput(
                                            InputValue::makeText(QStringLiteral("32")));
                                        r.proc->provideInput(
                                            InputValue::makePoint(Vec2d{b.x, b.y - 0.5}));
                                        r.proc->provideInput(InputValue::makePoint(b));
                                        r.proc->provideInput(InputValue::makeFinish());
                                    } else {
                                        r.submit(QStringLiteral("PCBROUTE NET %1 %2 %3")
                                                     .arg(net, pointToken(a), pointToken(b)));
                                    }
                                    trace << net + QStringLiteral(" +")
                                                 + QString::number(r.doc->undoDepth() - d);
                                }
                                detail = trace.join(QStringLiteral(" ; "));
                            });
        m.detail = detail;
        rows.push_back(m);
    }

    // (4) The same re-route, but each one wrapped in a GESTURE (PCB-B1's
    // Document::beginGesture): the unit of one user action, whatever the number of
    // commands. If (3) reads eight and this reads four, the second step is the
    // unroute and the fix is to name the gesture.
    {
        BoardRig rig;
        Measure m = measure(rig, QStringLiteral("4 x gesture[PCBTRACKDEL NET + PCBROUTE]"),
                            [](BoardRig& r) {
                                for (const QString& net : fourNets()) {
                                    Vec2d a, b;
                                    if (!linkOf(*r.doc, net, a, b))
                                        continue;
                                    r.doc->beginGesture(
                                        QStringLiteral("re-route %1").arg(net));
                                    r.submit(QStringLiteral("PCBTRACKDEL NET %1").arg(net));
                                    r.submit(QStringLiteral("PCBROUTE NET %1 %2 %3")
                                                 .arg(net, pointToken(a), pointToken(b)));
                                    r.doc->endGesture();
                                }
                            });
        rows.push_back(m);
    }

    // (5) One invocation, three nets: ACTIVEROUTE's bundle. The unroutes are the
    // PREPARATION (outside the measurement); what is counted is the bundle itself,
    // which the card says must be ONE gesture. The file's GND fill is taken out for
    // this row only (PcbPourFixture.h): the guide crosses it, and a pour measured as
    // copper would refuse the lanes for a reason that has nothing to do with the
    // journal.
    {
        BoardRig rig;
        REQUIRE(rig.ok());
        removePours(*rig.doc);
        for (const char* net : {"NetD10_1", "NetD10_2", "NetD10_4"})
            rig.submit(QStringLiteral("PCBTRACKDEL NET %1").arg(QLatin1String(net)));
        Measure m = measure(rig, QStringLiteral("1 x ACTIVEROUTE (bundle of 3 nets)"),
                            [&detail](BoardRig& r) {
                                const int d = r.doc->undoDepth();
                                r.submit(QStringLiteral("ACTIVEROUTE NET NetD10_1 NET NetD10_2 "
                                                        "NET NetD10_4 GUIDE 139,55.8 139,52.5 "
                                                        "LAYER 1"));
                                detail = QStringLiteral("bundle journal +%1")
                                             .arg(r.doc->undoDepth() - d);
                            });
        m.detail = detail;
        rows.push_back(m);
    }

    // (6) The C2 exception, measured rather than quoted: the in-route gloss splits
    // the gesture in two on purpose (the copper drawn becomes one step, the gloss
    // another, so Escape can unwind exactly the gloss). Same corridor and same
    // corner shape as tests/test_pcb_gloss_live.cpp, so the gloss has work to do.
    {
        BoardRig rig;
        REQUIRE(rig.ok());
        removePours(*rig.doc);
        rig.submit(QStringLiteral("PCBTRACKDEL NET NetD10_1"));
        Measure m = measure(rig, QStringLiteral("1 x PCBROUTE with corners + GLOSS (C2)"),
                            [&detail](BoardRig& r) {
                                const int d = r.doc->undoDepth();
                                r.submit(QStringLiteral("PCBROUTE ANGLE 90"), false);
                                r.proc->provideInput(InputValue::makePoint(Vec2d{137.795, 56.2}));
                                r.proc->provideInput(InputValue::makePoint(Vec2d{137.795, 54.0}));
                                r.proc->provideInput(InputValue::makePoint(Vec2d{137.795, 53.0}));
                                r.proc->provideInput(InputValue::makePoint(Vec2d{137.300, 52.15}));
                                const int drawn = r.doc->undoDepth() - d;
                                r.proc->provideInput(
                                    InputValue::makeKeyword(QStringLiteral("GLOSS")));
                                r.proc->provideInput(InputValue::makeText(QStringLiteral("NEXT")));
                                const int glossed = r.doc->undoDepth() - d - drawn;
                                r.proc->provideInput(InputValue::makeFinish());
                                detail = QStringLiteral("copper +%1, gloss +%2")
                                             .arg(drawn)
                                             .arg(glossed);
                            });
        m.detail = detail;
        rows.push_back(m);
    }

    // (7) A route that CHANGES LAYER: the card asks whether "la pose du via" is the
    // second step. The via goes down inside the route's own transaction, so the
    // gesture is still one step — measured, not assumed.
    {
        BoardRig rig;
        REQUIRE(rig.ok());
        removePours(*rig.doc); // the corridor may cross the file's fill
        Measure m = measure(rig, QStringLiteral("1 x PCBROUTE with a VIA (layer change)"),
                            [&detail](BoardRig& r) {
                                Vec2d a, b;
                                if (!linkOf(*r.doc, QStringLiteral("NetD10_2"), a, b)) {
                                    detail = QStringLiteral("no pad pair");
                                    return;
                                }
                                const int viasBefore = countRole(*r.doc, QStringLiteral("via"));
                                const int d = r.doc->undoDepth();
                                r.submit(QStringLiteral("PCBROUTE NET NetD10_2"), false);
                                r.proc->provideInput(InputValue::makePoint(a));
                                r.proc->provideInput(InputValue::makePoint(Vec2d{a.x, a.y + 1.0}));
                                r.proc->provideInput(InputValue::makeKeyword(QStringLiteral("VIA")));
                                r.proc->provideInput(InputValue::makeText(QStringLiteral("32")));
                                r.proc->provideInput(InputValue::makePoint(Vec2d{b.x, b.y - 0.5}));
                                r.proc->provideInput(InputValue::makeFinish());
                                detail = QStringLiteral("journal +%1, vias %2 -> %3")
                                             .arg(r.doc->undoDepth() - d)
                                             .arg(viasBefore)
                                             .arg(countRole(*r.doc, QStringLiteral("via")));
                            });
        m.detail = detail;
        rows.push_back(m);
    }

    const QString table = tableText(rows);
    WARN("PCB-UX3 journal table (S5M0PCBA1):\n" + table.toStdString());
    UNSCOPED_INFO(table.toStdString());

    // The measurement is only meaningful if the copper was actually written.
    for (const Measure& m : rows) {
        INFO(m.name.toStdString());
        CHECK(m.moved);
    }
}

// ---------------------------------------------------------------------------
// THE CONTRACT, in the default suite: a user gesture is ONE journal step.
//
// The measurement above decides WHAT the step count is; these two cases keep it
// from drifting, on a four-net toy board so they cost milliseconds and run on
// every machine (no reference kit needed).
//
//   * four routes, one per net, are FOUR user gestures: four steps, and each
//     Ctrl+Z gives back exactly one net's copper;
//   * the same four routes inside ONE gesture (Document::beginGesture) are ONE
//     user gesture: a single step, UNDO -> the digest before, REDO -> the digest
//     after.
// ---------------------------------------------------------------------------

namespace {

struct ToyRig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor proc{ctx};

    ToyRig()
    {
        registerBuiltinCommands(proc);
        documentWorkplane(doc) = WorkPlane{};
        doc.setPcbDesign(pcb::pcbDesignToJson(toyNets(), toyRules()));
        doc.beginTransaction(QStringLiteral("build"));
        for (int i = 1; i <= 4; ++i) {
            const QString net = QStringLiteral("N%1").arg(i);
            const double y = 10.0 * double(i - 1);
            addPad(doc, Vec2d{0.0, y}, net, QStringLiteral("J1"), QString::number(i));
            addPad(doc, Vec2d{10.0, y}, net, QStringLiteral("J2"), QString::number(i));
        }
        doc.commitTransaction();
    }

    bool submit(const QString& line, bool strict = true)
    {
        return proc.submit(line, strict).ok;
    }

    static void addPad(Document& doc, const Vec2d& c, const QString& net, const QString& comp,
                       const QString& pad)
    {
        const double h = 0.5;
        std::vector<PolyVertex> verts{PolyVertex{Vec2d{c.x - h, c.y - h}, 0.0},
                                      PolyVertex{Vec2d{c.x + h, c.y - h}, 0.0},
                                      PolyVertex{Vec2d{c.x + h, c.y + h}, 0.0},
                                      PolyVertex{Vec2d{c.x - h, c.y + h}, 0.0}};
        auto p = std::make_unique<PolylineEntity>(std::move(verts), true);
        p->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
        p->setExtraValue(QStringLiteral("pcb.net"), net);
        p->setExtraValue(QStringLiteral("pcb.layer"), 1);
        p->setExtraValue(QStringLiteral("pcb.comp"), comp);
        p->setExtraValue(QStringLiteral("pcb.pad"), pad);
        doc.addEntity(std::move(p));
    }

    static pcb::NetClassSet toyNets()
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

    static pcb::RuleLibrary toyRules()
    {
        pcb::DesignRule width;
        width.kind = QStringLiteral("Width");
        width.name = QStringLiteral("Width");
        width.priority = 1;
        width.scope1 = QStringLiteral("All");
        width.scope2 = QStringLiteral("All");
        width.params.push_back(pcb::makeRuleParam(QStringLiteral("MINLIMIT"),
                                                  QStringLiteral("0.1mm")));
        width.params.push_back(pcb::makeRuleParam(QStringLiteral("MAXLIMIT"),
                                                  QStringLiteral("10mm")));
        width.params.push_back(pcb::makeRuleParam(QStringLiteral("PREFEREDWIDTH"),
                                                  QStringLiteral("0.25mm")));
        pcb::DesignRule clearance;
        clearance.kind = QStringLiteral("Clearance");
        clearance.name = QStringLiteral("Clearance");
        clearance.priority = 1;
        clearance.scope1 = QStringLiteral("All");
        clearance.scope2 = QStringLiteral("All");
        clearance.params.push_back(pcb::makeRuleParam(QStringLiteral("GAP"),
                                                     QStringLiteral("0.2mm")));
        pcb::RuleSet board;
        board.name = QStringLiteral("board");
        board.priority = 1;
        board.applied = true;
        board.source = QStringLiteral("test");
        board.rules.rules.push_back(width);
        board.rules.rules.push_back(clearance);
        pcb::RuleLibrary lib;
        lib.add(board);
        return lib;
    }
};

// The four routes of the contract, in the order a hand would do them.
bool routeFour(ToyRig& t)
{
    for (int i = 1; i <= 4; ++i) {
        const double y = 10.0 * double(i - 1);
        if (!t.submit(QStringLiteral("PCBROUTE NET N%1 0,%2 10,%3")
                          .arg(i)
                          .arg(y, 0, 'f', 1)
                          .arg(y, 0, 'f', 1)))
            return false;
    }
    return true;
}

} // namespace

TEST_CASE("PCB-UX3 contract: four nets routed one by one are four gestures, four undos",
          "[undo][pcb]")
{
    ToyRig t;
    const QString before = stateDigest(t.doc);
    REQUIRE(t.doc.undoDepth() == 1); // the board itself

    REQUIRE(routeFour(t));
    const QString after = stateDigest(t.doc);
    CHECK(after != before);
    CHECK(t.doc.undoDepth() == 5); // four routes, four steps — no hidden fifth

    // Each Ctrl+Z gives back exactly ONE net: the copper of the other three stays.
    int net = 4;
    while (t.doc.undoDepth() > 1) {
        const QString netName = QStringLiteral("N%1").arg(net);
        REQUIRE(t.submit(QStringLiteral("UNDO")));
        CHECK(countRoleNet(t.doc, QStringLiteral("track"), netName) == 0);
        for (int other = 1; other < net; ++other)
            CHECK(countRoleNet(t.doc, QStringLiteral("track"),
                               QStringLiteral("N%1").arg(other))
                  > 0);
        --net;
    }
    CHECK(stateDigest(t.doc) == before);

    // ... and four redos put all four back, byte for byte.
    for (int i = 0; i < 4; ++i)
        REQUIRE(t.submit(QStringLiteral("REDO")));
    CHECK(stateDigest(t.doc) == after);
}

TEST_CASE("PCB-UX3 contract: the same four nets inside ONE gesture are ONE undo",
          "[undo][pcb]")
{
    ToyRig t;
    const QString before = stateDigest(t.doc);

    t.doc.beginGesture(QStringLiteral("route N1..N4"));
    REQUIRE(routeFour(t));
    CHECK(t.doc.undoDepth() == 1); // nothing has reached the journal yet
    t.doc.endGesture();

    const QString after = stateDigest(t.doc);
    CHECK(after != before);
    CHECK(t.doc.undoDepth() == 2); // ONE step for four routes

    REQUIRE(t.submit(QStringLiteral("UNDO")));
    CHECK(stateDigest(t.doc) == before);
    REQUIRE(t.submit(QStringLiteral("REDO")));
    CHECK(stateDigest(t.doc) == after);
}
