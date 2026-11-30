#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>

#include <QJsonArray>
#include <QJsonObject>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/Inspect.h"
#include "query/Mask.h"
#include "query/Query.h"
#include "render/HitTest.h"

// E2 — SELECTION BY PRIORITY and INSPECTION of a board, proven without a GUI.
//
// What this file pins down, in the order the card asks for it:
//
//   * INSPECTION is one implementation for the status bar, the Properties dock
//     and PCBINSPECT: the object's raw tags, the net's members (the numbers
//     NETLIST PCB prints) and the component's footprint — the one field the
//     entity tags never carry, which is why the document grew a component table;
//   * the PICK PRIORITY is the renderer's own order made explicit: the layer
//     painted last (highest Layer::rank) wins over a NEARER object on a lower
//     layer, ties fall to distance then to draw order, and the answer does not
//     depend on the order the entities were added in;
//   * a board's pad/via/fill/region is a SOLID AREA: a click in the middle of a
//     pad selects it (the stroke-only distance would select nothing at all),
//     while a plain closed polyline of the same shape keeps stroke semantics;
//   * QUERY FILTER (Altium's F12) selects the matches, dims and locks the rest,
//     and QUERY UNMASK brings the visibility digest back to the exact value it
//     had before — the round trip, with the objects out of reach in between.

using namespace viki;

namespace {

EntityId addTagged(Document& doc, std::unique_ptr<Entity> e, const QString& role,
                   LayerId layer, const QString& net = QString())
{
    e->setLayerId(layer);
    e->setExtraValue(QStringLiteral("pcb.role"), role);
    if (!net.isEmpty())
        e->setExtraValue(QStringLiteral("pcb.net"), net);
    return doc.addEntity(std::move(e));
}

std::unique_ptr<Entity> stroke(const std::vector<Vec2d>& pts, bool closed)
{
    std::vector<PolyVertex> verts;
    for (const Vec2d& p : pts)
        verts.push_back(PolyVertex{p, 0.0});
    return std::make_unique<PolylineEntity>(std::move(verts), closed);
}

std::unique_ptr<Entity> rect(double x0, double y0, double x1, double y1)
{
    return stroke({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, true);
}

// A board with two nets, a silkscreen designator over a pad, and one pad that
// sits strictly under a silk line — the geometry the priority rule is about.
struct ProbeBoard {
    Document doc;
    LayerId copper = 0;   // rank 20
    LayerId silk = 0;     // rank 40, painted (and picked) first
    LayerId bottom = 0;   // rank 10
    EntityId padGnd = 0;      // pad 1 of U1, on `copper`, at (10,10)..(11.5,11.5)
    EntityId padVcc = 0;      // pad 2 of U1
    EntityId trackGnd = 0;    // GND track under the silk line
    EntityId silkLine = 0;    // silk segment crossing the track at (12, 10.75)
    EntityId designator = 0;  // silk text over the pad

    ProbeBoard()
    {
        copper = doc.ensureLayer(QStringLiteral("PCB_Cu_Top"));
        silk = doc.ensureLayer(QStringLiteral("PCB_Overlay_Top"));
        bottom = doc.ensureLayer(QStringLiteral("PCB_Cu_Bottom"));
        doc.setLayerRank(copper, 20);
        doc.setLayerRank(silk, 40);
        doc.setLayerRank(bottom, 10);

        doc.beginTransaction(QStringLiteral("probe board"));
        padGnd = addTagged(doc, rect(10.0, 10.0, 11.5, 11.5), QStringLiteral("pad"),
                           copper, QStringLiteral("GND"));
        if (Entity* e = doc.entity(padGnd)) {
            e->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("U1"));
            e->setExtraValue(QStringLiteral("pcb.pad"), QStringLiteral("1"));
            e->setExtraValue(QStringLiteral("pcb.layer"), 1);
        }
        padVcc = addTagged(doc, rect(14.0, 10.0, 15.5, 11.5), QStringLiteral("pad"),
                           copper, QStringLiteral("VCC"));
        if (Entity* e = doc.entity(padVcc)) {
            e->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("U1"));
            e->setExtraValue(QStringLiteral("pcb.pad"), QStringLiteral("2"));
            e->setExtraValue(QStringLiteral("pcb.layer"), 1);
        }
        // A GND track on the copper layer, and a silk line crossing it: the two
        // objects a click at the crossing has to arbitrate.
        trackGnd = addTagged(doc, stroke({{18.0, 5.0}, {18.0, 20.0}}, false),
                             QStringLiteral("track"), copper, QStringLiteral("GND"));
        if (Entity* e = doc.entity(trackGnd))
            e->setExtraValue(QStringLiteral("pcb.layer"), 1);
        silkLine = addTagged(doc, stroke({{5.0, 13.0}, {20.0, 13.0}}, false),
                             QStringLiteral("text"), silk);
        if (Entity* e = doc.entity(silkLine))
            e->setExtraValue(QStringLiteral("pcb.text"), QStringLiteral("silk"));
        // A designator whose ink sits inside the first pad's area.
        designator = addTagged(doc,
                               std::make_unique<TextEntity>(Vec2d{10.4, 10.6}, 0.8, 0.0,
                                                            QStringLiteral("U1")),
                               QStringLiteral("designator"), silk);
        if (Entity* e = doc.entity(designator)) {
            e->setExtraValue(QStringLiteral("pcb.comp"), QStringLiteral("U1"));
            e->setExtraValue(QStringLiteral("pcb.text"), QStringLiteral("designator"));
        }
        doc.commitTransaction();

        // The component table the .PcbDoc importer writes (E2): the footprint is
        // NOT derivable from the tags, so the document carries it.
        doc.setPcbComponents(QJsonObject{
            {QStringLiteral("version"), 1},
            {QStringLiteral("components"),
             QJsonArray{QJsonObject{
                 {QStringLiteral("designator"), QStringLiteral("U1")},
                 {QStringLiteral("pattern"), QStringLiteral("SOIC-8")},
                 {QStringLiteral("layer"), QStringLiteral("PCB_Cu_Top")},
                 {QStringLiteral("altiumLayer"), 1},
                 {QStringLiteral("x"), 12.0},
                 {QStringLiteral("y"), 10.75},
                 {QStringLiteral("rotation"), 90.0},
             }}},
        });
    }
};

} // namespace

// ------------------------------------------------------------------ inspect

TEST_CASE("pcb inspect: an object reports its tagged fields and its place in the stack",
          "[pcb][inspect]")
{
    ProbeBoard b;
    const pcb::ObjectInfo o = pcb::inspectObject(b.doc, b.padGnd);
    REQUIRE(o.valid);
    REQUIRE(o.type == QStringLiteral("polyline"));
    REQUIRE(o.role == QStringLiteral("pad"));
    REQUIRE(o.net == QStringLiteral("GND"));
    REQUIRE(o.component == QStringLiteral("U1"));
    REQUIRE(o.pad == QStringLiteral("1"));
    REQUIRE(o.layerName == QStringLiteral("PCB_Cu_Top"));
    REQUIRE(o.layerNumber == 1);
    REQUIRE(o.layerRank == 20);
    REQUIRE(o.bounds.width() == 1.5);
    REQUIRE(o.tags.contains(QStringLiteral("pcb.role")));

    // The one-line summary the status bar shows: role+pad · layer · net · comp.pad.
    REQUIRE(o.summary() == QStringLiteral("pad 1 · PCB_Cu_Top · net GND · U1.1"));

    // An entity that is not a board object is still inspectable, with empty tags.
    Document plain;
    plain.beginTransaction(QStringLiteral("plain"));
    const EntityId circle = plain.addEntity(std::make_unique<CircleEntity>(Vec2d{0, 0}, 1.0));
    plain.commitTransaction();
    const pcb::ObjectInfo p = pcb::inspectObject(plain, circle);
    REQUIRE(p.valid);
    REQUIRE(p.role.isEmpty());
    REQUIRE(p.summary() == QStringLiteral("circle · 0 · no net"));
    REQUIRE_FALSE(pcb::isBoard(plain));
    REQUIRE(pcb::isBoard(b.doc));

    // And an id that does not exist is reported as such, never as an empty object.
    REQUIRE_FALSE(pcb::inspectObject(b.doc, 9999).valid);
    REQUIRE(pcb::inspectToText(pcb::inspectObject(b.doc, 9999)).front().contains(
        QStringLiteral("no object with id 9999")));
}

TEST_CASE("pcb inspect: a net reports the members NETLIST prints, not the tag count",
          "[pcb][inspect]")
{
    ProbeBoard b;
    const pcb::NetInfo gnd = pcb::inspectNet(b.doc, QStringLiteral("GND"));
    REQUIRE(gnd.valid);
    REQUIRE(gnd.pads == 1);
    REQUIRE(gnd.tracks == 1);
    REQUIRE(gnd.copper() == 1);
    REQUIRE(gnd.padRefs == QStringList{QStringLiteral("U1.1")});
    // The objects ON the net: the pad and the track. The silk line carries no
    // net, and the designator's tag would not put it on the net either.
    REQUIRE(gnd.ids.size() == 2);
    REQUIRE(std::find(gnd.ids.begin(), gnd.ids.end(), b.padGnd) != gnd.ids.end());
    REQUIRE(std::find(gnd.ids.begin(), gnd.ids.end(), b.trackGnd) != gnd.ids.end());

    const pcb::NetInfo unknown = pcb::inspectNet(b.doc, QStringLiteral("NOPE"));
    REQUIRE_FALSE(unknown.valid);
    REQUIRE(pcb::netNames(b.doc) ==
            QStringList{QStringLiteral("GND"), QStringLiteral("VCC")});
}

TEST_CASE("pcb inspect: a component reports the footprint the document table carries",
          "[pcb][inspect]")
{
    ProbeBoard b;
    const pcb::ComponentInfo u1 = pcb::inspectComponent(b.doc, QStringLiteral("U1"));
    REQUIRE(u1.valid);
    REQUIRE(u1.footprint == QStringLiteral("SOIC-8"));
    REQUIRE(u1.layer == QStringLiteral("PCB_Cu_Top"));
    REQUIRE(u1.altiumLayer == 1);
    REQUIRE(u1.rotationDeg == 90.0);
    REQUIRE(u1.padNames == QStringList({QStringLiteral("1"), QStringLiteral("2")}));
    REQUIRE(u1.nets == QStringList({QStringLiteral("GND"), QStringLiteral("VCC")}));
    // The two pads and the designator: every entity tagged U1 (the silk line is
    // board artwork, it names no component).
    REQUIRE(u1.ids.size() == 3);

    // A document without the component table says "unknown" — it never guesses a
    // footprint from pad shapes.
    b.doc.setPcbComponents(QJsonObject());
    const pcb::ComponentInfo lost = pcb::inspectComponent(b.doc, QStringLiteral("U1"));
    REQUIRE(lost.valid);
    REQUIRE(lost.footprint.isEmpty());
    REQUIRE(lost.padNames.size() == 2);

    REQUIRE_FALSE(pcb::inspectComponent(b.doc, QStringLiteral("U9")).valid);
    REQUIRE(pcb::componentDesignators(b.doc) == QStringList{QStringLiteral("U1")});
}

// --------------------------------------------------------------------- pick

TEST_CASE("pcb pick: the layer painted last wins over a nearer object below it",
          "[pcb][pick]")
{
    ProbeBoard b;
    // (10.75, 10.75) is exactly ON the copper track and exactly ON the silk line:
    // both are at distance 0, so only the layer rule can decide — and it must
    // decide for the silk, the layer the renderer paints last.
    const std::vector<hittest::PickHit> stack =
        hittest::pickStack(b.doc, Vec2d{18.0, 13.0}, 0.2);
    REQUIRE(stack.size() == 2);
    REQUIRE(stack[0].id == b.silkLine);
    REQUIRE(stack[0].layerRank == 40);
    REQUIRE(stack[1].id == b.trackGnd);
    REQUIRE(stack[1].layerRank == 20);
    REQUIRE(hittest::pickTopmost(b.doc, Vec2d{18.0, 13.0}, 0.2) == b.silkLine);

    // A point where the LOWER object is the nearer one: the silk is 0.05 mm away
    // and the track is right under the cursor. Rank still wins.
    const std::vector<hittest::PickHit> off =
        hittest::pickStack(b.doc, Vec2d{18.0, 12.95}, 0.2);
    REQUIRE(off.size() == 2);
    REQUIRE(off[0].id == b.silkLine);
    REQUIRE(off[1].id == b.trackGnd);
    REQUIRE(off[1].distance < off[0].distance); // the nearer one is NOT the chosen one
    REQUIRE(hittest::pickTopmost(b.doc, Vec2d{18.0, 12.95}, 0.2) == b.silkLine);

    // The old nearest-first rule would have answered the track: the difference
    // between the two functions IS the card's decision.
    REQUIRE(hittest::pick(b.doc, Vec2d{18.0, 12.95}, 0.2) == b.trackGnd);

    // Stable: the same question asked ten times gives the same object.
    for (int i = 0; i < 10; ++i)
        REQUIRE(hittest::pickTopmost(b.doc, Vec2d{18.0, 13.0}, 0.2) == b.silkLine);
}

TEST_CASE("pcb pick: the same board built in the opposite order answers the same",
          "[pcb][pick]")
{
    // Draw order is the LAST tiebreaker, never the first: adding the silk line
    // before or after the track must not change which object a click takes.
    Document doc;
    const LayerId copper = doc.ensureLayer(QStringLiteral("PCB_Cu_Top"));
    const LayerId silk = doc.ensureLayer(QStringLiteral("PCB_Overlay_Top"));
    doc.setLayerRank(copper, 20);
    doc.setLayerRank(silk, 40);
    doc.beginTransaction(QStringLiteral("reversed"));
    EntityId silkFirst = addTagged(doc, stroke({{5.0, 10.75}, {20.0, 10.75}}, false),
                                   QStringLiteral("text"), silk);
    EntityId trackSecond = addTagged(doc, stroke({{10.75, 5.0}, {10.75, 20.0}}, false),
                                     QStringLiteral("track"), copper);
    doc.commitTransaction();
    REQUIRE(hittest::pickTopmost(doc, Vec2d{10.75, 10.75}, 0.2) == silkFirst);
    REQUIRE(hittest::pickTopmost(doc, Vec2d{10.75, 10.75}, 0.2) != trackSecond);

    // Within ONE layer, the last drawn still wins — the tie-break is preserved.
    Document flat;
    const LayerId only = flat.ensureLayer(QStringLiteral("Wires"));
    flat.beginTransaction(QStringLiteral("flat"));
    const EntityId first = addTagged(flat, stroke({{0.0, 0.0}, {10.0, 0.0}}, false),
                                     QStringLiteral("track"), only);
    const EntityId second = addTagged(flat, stroke({{0.0, 0.0}, {10.0, 0.0}}, false),
                                      QStringLiteral("track"), only);
    flat.commitTransaction();
    REQUIRE(hittest::pickTopmost(flat, Vec2d{5.0, 0.0}, 0.2) == second);
    REQUIRE(first != second);
}

TEST_CASE("pcb pick: a pad is a solid area, a drawing is not", "[pcb][pick]")
{
    ProbeBoard b;
    // The middle of a 1.5 mm pad: 0.75 mm from every edge, i.e. FAR outside any
    // pick tolerance. Without the solid-area rule this click would select
    // nothing at all — on a board, that is not a usable editor.
    const Vec2d middle{10.75, 10.75};
    REQUIRE(hittest::pickTopmost(b.doc, middle, 0.05) == b.padGnd);
    // At a loose tolerance the designator ink (rank 40) reaches the same point:
    // the pad is still the nearest, and the silk still wins. Two rules, one answer.
    REQUIRE(hittest::pickTopmost(b.doc, middle, 0.5) == b.designator);
    // 0.3 mm inside a corner, away from every other object.
    const Vec2d inside{10.15, 11.35};
    REQUIRE(hittest::pickTopmost(b.doc, inside, 0.05) == b.padGnd);

    // The same closed rectangle WITHOUT a pcb role keeps stroke semantics: its
    // interior is not a hit. This is what keeps the rule confined to boards.
    Document plain;
    const LayerId layer = plain.ensureLayer(QStringLiteral("Layer0"));
    plain.beginTransaction(QStringLiteral("plain rect"));
    const EntityId rectId = plain.addEntity(rect(0.0, 0.0, 1.5, 1.5));
    plain.commitTransaction();
    REQUIRE(hittest::pickTopmost(plain, Vec2d{0.75, 0.75}, 0.05) == kInvalidEntityId);
    // ... and it is still picked by its outline.
    REQUIRE(hittest::pickTopmost(plain, Vec2d{0.0, 0.75}, 0.05) == rectId);
    REQUIRE(layer != 0);
}

// ------------------------------------------------------------------- filter

TEST_CASE("query filter: the matches are selected, the rest is locked, and unmasking restores",
          "[pcb][query][filter]")
{
    ProbeBoard b;
    SelectionSet selection;
    CommandContext ctx(b.doc, selection, nullptr);
    CommandProcessor proc(ctx);
    registerBuiltinCommands(proc);

    const QString before = query::visibilityDigest(b.doc, ctx.mask());
    REQUIRE(b.doc.entityCount() == 5);

    const auto run = proc.submit(QStringLiteral("QUERY FILTER InNet('GND')"), true);
    REQUIRE(run.ok);
    // The GND objects are selected...
    REQUIRE(selection.size() == 2);
    REQUIRE(selection.contains(b.padGnd));
    REQUIRE(selection.contains(b.trackGnd));
    // ... and everything else is dimmed AND locked: one gesture, both halves.
    REQUIRE(ctx.mask().size() == 3);
    REQUIRE(ctx.mask().masked(b.silkLine));
    REQUIRE(ctx.mask().masked(b.designator));
    REQUIRE(ctx.mask().masked(b.padVcc));
    REQUIRE(ctx.mask().editable(b.padGnd));

    // A click on a locked object takes the next reachable one instead of it —
    // the mask is a state, not a hint (a click is a click, even headless).
    REQUIRE(proc.submit(QStringLiteral("PCBPICK 18.0,13.0"), true).ok);
    REQUIRE(selection.size() == 1);
    REQUIRE(selection.contains(b.trackGnd)); // silk is masked, the track is not

    // Lifting the mask brings the visibility digest back to the exact value it
    // had before the filter: the round trip M4 promises, through the F12 gesture.
    REQUIRE(proc.submit(QStringLiteral("QUERY UNMASK"), true).ok);
    REQUIRE(ctx.mask().isEmpty());
    REQUIRE(query::visibilityDigest(b.doc, ctx.mask()) == before);

    // And the mask really was what stood between the click and the silk.
    REQUIRE(proc.submit(QStringLiteral("PCBPICK 18.0,13.0"), true).ok);
    REQUIRE(selection.size() == 1);
    REQUIRE(selection.contains(b.silkLine));
}
