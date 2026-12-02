#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <memory>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <Bnd_Box.hxx>
#include <BRepBndLib.hxx>
#include <BRepPrimAPI_MakeBox.hxx>

#include "cmd/CommandProcessor.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "doc/Document.h"
#include "io/NativeStore.h"
#include "io/PcbDocIo.h"
#include "io/QueryJson.h"
#include "io/StepIo.h"
#include "io/altium/Board6Io.h"
#include "pcb/Board3d.h"
#include "pcb/Placement3d.h"
#include "solid/SolidEntity.h"

// LIB-8 — THE BOARD IN 3D: the substrate, the placed bodies, and the rule that
// the composition is a VIEW (the document does not move).
//
// The claims locked here, each one a way the feature could be a lie:
//
//  1. THE CONTOUR IS THE BOARD'S OWN. `Board6` states the outline as a run of
//     KEY=VALUE properties; a ring read from it must land on the file's own
//     numbers (a 13-vertex S5M0PCBA1 gives 12 after the repeated closing point),
//     and an ARC is flattened only when its centre/radius/angles agree with its
//     two ends — otherwise it is REFUSED by name.
//  2. THE THICKNESS IS THE STACK'S. Five physical layers on the reference board
//     (copper + core + two solder-resist) sum to 16.2 mil = 0.41148 mm; a board
//     that states none falls back to 1.600 mm BY NAME.
//  3. A BODY LANDS WHERE ITS PADS SAY. A top-side part keeps its footprint
//     frame; a bottom-side part gets the measured half-turn about X
//     (pcb/Placement3d.h) and hangs below z = 0. Both are asserted on exact
//     boxes computed by hand, not read back from the code that produced them.
//  4. A BODY THAT WOULD ENTER THE BOARD IS NAMED. Sink depth in millimetres, per
//     component, plus the count — never moved in silence.
//  5. THE DOCUMENT DOES NOT MOVE. Digest before == digest after, on the
//     synthetic board and on the real S5M0PCBA1.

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
};

// A box written as a real STEP file through the project's own exporter, so the
// reader under test is the one a user has. BRepPrimAPI_MakeBox puts the box at
// the ORIGIN corner: x in [0,dx], y in [0,dy], z in [0,dz].
bool writeBoxStep(const QString& path, double dx, double dy, double dz)
{
    Document doc;
    {
        TransactionScope tx(doc, QStringLiteral("box"));
        doc.addEntity(std::make_unique<SolidEntity>(BRepPrimAPI_MakeBox(dx, dy, dz).Solid()));
        tx.commit();
    }
    const StepResult r = exportStep(doc, path);
    return r.ok && QFileInfo::exists(path);
}

bool writeText(const QString& path, const QString& text)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
        return false;
    f.write(text.toUtf8());
    return true;
}

// A `.kicad_mod` with two pads and a model reference — the shortest real door
// into the native library (IMPORTKICADMOD writes the `.vkd`).
QString modText(const QString& name, const QString& model, double modelOffsetZ)
{
    return QStringLiteral(
               "(footprint \"%1\" (version 20221018) (generator pcbnew)\n"
               "  (layer \"F.Cu\")\n"
               "  (attr smd)\n"
               "  (fp_text reference \"REF**\" (at 0 0) (layer \"F.SilkS\")\n"
               "    (effects (font (size 1 1) (thickness 0.15))))\n"
               "  (pad \"1\" smd rect (at -1 0) (size 0.6 0.6) (layers \"F.Cu\"))\n"
               "  (pad \"2\" smd rect (at 1 0) (size 0.6 0.6) (layers \"F.Cu\"))\n"
               "  (model \"%2\"\n"
               "    (offset (xyz 0 0 %3))\n"
               "    (scale (xyz 1 1 1))\n"
               "    (rotate (xyz 0 0 0))))\n")
        .arg(name, model)
        .arg(modelOffsetZ, 0, 'f', 6);
}

// VIKICAD_FOOTPRINTS for the duration of a case: the composition scans the
// library, and a test must never depend on what the shipped one happens to hold.
struct LibraryRoot {
    QByteArray old;
    bool had = false;
    explicit LibraryRoot(const QString& dir)
    {
        old = qgetenv("VIKICAD_FOOTPRINTS");
        had = !old.isEmpty();
        qputenv("VIKICAD_FOOTPRINTS", dir.toLocal8Bit());
    }
    ~LibraryRoot()
    {
        if (had)
            qputenv("VIKICAD_FOOTPRINTS", old);
        else
            qunsetenv("VIKICAD_FOOTPRINTS");
    }
};

// The "pcb_board" object as the importer writes it: a ring (mm), its area and
// box, and a stack whose layers state heights.
QJsonObject boardObject(const QJsonArray& ring, const QJsonArray& heightsMm,
                        const QStringList& names)
{
    double twice = 0.0;
    double xMin = 1e30, xMax = -1e30, yMin = 1e30, yMax = -1e30;
    const int n = ring.size();
    for (int i = 0; i < n; ++i) {
        const QJsonArray a = ring.at(i).toArray();
        const QJsonArray b = ring.at((i + 1) % n).toArray();
        twice += a.at(0).toDouble() * b.at(1).toDouble() - b.at(0).toDouble() * a.at(1).toDouble();
        xMin = std::min(xMin, a.at(0).toDouble());
        xMax = std::max(xMax, a.at(0).toDouble());
        yMin = std::min(yMin, a.at(1).toDouble());
        yMax = std::max(yMax, a.at(1).toDouble());
    }
    QJsonArray layers;
    double total = 0.0;
    for (int i = 0; i < heightsMm.size(); ++i) {
        const double h = heightsMm.at(i).toDouble();
        total += h;
        layers.append(QJsonObject{
            {QStringLiteral("name"), names.value(i)},
            {QStringLiteral("kind"), i == 0 ? QStringLiteral("solder-resist")
                                            : (i == 1 ? QStringLiteral("copper")
                                                      : (i == 2 ? QStringLiteral("core")
                                                                : QStringLiteral("copper")))},
            {QStringLiteral("height"), h},
            {QStringLiteral("material"), i == 2 ? QStringLiteral("FR-4") : QString()},
        });
    }
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("outline"),
         QJsonObject{{QStringLiteral("source"), QStringLiteral("Board6")},
                     {QStringLiteral("layer"), QStringLiteral("TOP")},
                     {QStringLiteral("vertices"), ring},
                     {QStringLiteral("vertexCount"), n},
                     {QStringLiteral("segments"), n},
                     {QStringLiteral("arcs"), 0},
                     {QStringLiteral("area"), std::abs(twice) * 0.5},
                     {QStringLiteral("bbox"), QJsonArray{xMin, yMin, xMax, yMax}}}},
        {QStringLiteral("stack"),
         QJsonObject{{QStringLiteral("source"), QStringLiteral("V9_STACK")},
                     {QStringLiteral("thickness"), total},
                     {QStringLiteral("layers"), layers}}},
    };
}

struct ComponentRow {
    QString designator;
    QString pattern;
    int layer = 1;
    double x = 0.0;
    double y = 0.0;
    double rotation = 0.0;
};

QJsonObject componentsObject(const std::vector<ComponentRow>& rows)
{
    QJsonArray comps;
    for (const ComponentRow& r : rows) {
        comps.append(QJsonObject{
            {QStringLiteral("designator"), r.designator},
            {QStringLiteral("pattern"), r.pattern},
            {QStringLiteral("altiumLayer"), r.layer},
            {QStringLiteral("x"), r.x},
            {QStringLiteral("y"), r.y},
            {QStringLiteral("rotation"), r.rotation},
        });
    }
    return QJsonObject{{QStringLiteral("version"), 1},
                       {QStringLiteral("components"), comps}};
}

void checkBox(const pcb::FootprintModelBox& b, double x0, double y0, double z0, double x1,
              double y1, double z1, double margin = 1e-6)
{
    REQUIRE(b.valid);
    CHECK(b.xMin == Approx(x0).margin(margin));
    CHECK(b.yMin == Approx(y0).margin(margin));
    CHECK(b.zMin == Approx(z0).margin(margin));
    CHECK(b.xMax == Approx(x1).margin(margin));
    CHECK(b.yMax == Approx(y1).margin(margin));
    CHECK(b.zMax == Approx(z1).margin(margin));
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Board6 — the contour and the stack, read from the stream's own bytes
// ---------------------------------------------------------------------------

TEST_CASE("board6: the outline ring and the layer stack come out of the record", "[pcb3d]")
{
    // Four corners of a 10 x 6 mm board, the closing point repeated (as
    // S5M0PCBA1 does), and a three-layer stack.
    const QString text =
        QStringLiteral("|KIND=Protel_Advanced_PCB|LAYER=UNKNOWN|V9_STACK_LAYER0_NAME=Top Layer|"
                       "V9_STACK_LAYER0_COPTHICK=1.4mil|V9_STACK_LAYER1_NAME=Dielectric 1|"
                       "V9_STACK_LAYER1_DIELHEIGHT=12.6mil|"
                       "V9_STACK_LAYER1_DIELMATERIAL=FR-4|"
                       "V9_STACK_LAYER2_NAME=Bottom Layer|V9_STACK_LAYER2_COPTHICK=1.4mil|"
                       "SELECTION=FALSE|LAYER=TOP|POLYGONTYPE=Polygon|"
                       "KIND0=0|VX0=0mil|VY0=0mil|"
                       "KIND1=0|VX1=393.7008mil|VY1=0mil|"
                       "KIND2=0|VX2=393.7008mil|VY2=236.2205mil|"
                       "KIND3=0|VX3=0mil|VY3=236.2205mil|"
                       "KIND4=0|VX4=0mil|VY4=0mil|");
    QByteArray data;
    const quint32 len = quint32(text.toLatin1().size());
    for (int i = 0; i < 4; ++i)
        data.append(char((len >> (8 * i)) & 0xFF));
    data.append(text.toLatin1());

    const altium::Board6Info info = altium::readBoard6(data);
    REQUIRE(info.outline.ok);
    // 5 stated vertices, the last equal to the first: 4 corners remain.
    CHECK(info.outline.vertices.size() == 4);
    CHECK(info.outline.layer == QLatin1String("TOP"));
    CHECK(info.outline.segments == 4);
    CHECK(info.outline.arcs == 0);
    CHECK(info.outline.areaMm2 == Approx(60.0).margin(1e-6));
    CHECK(info.outline.xMax == Approx(10.0).margin(1e-6));
    CHECK(info.outline.yMax == Approx(6.0).margin(1e-6));
    // 1.4 + 12.6 + 1.4 = 15.4 mil = 0.39116 mm
    REQUIRE(info.stack.size() == 3);
    CHECK(info.stackSource == QLatin1String("V9_STACK"));
    CHECK(info.stackThicknessMm == Approx(0.39116).margin(1e-9));
    CHECK(info.stack[0].kind == QLatin1String("copper"));
    CHECK(info.stack[1].kind == QLatin1String("core"));
    CHECK(info.stack[1].material == QLatin1String("FR-4"));
}

TEST_CASE("board6: an arc is flattened only when its own numbers place it", "[pcb3d]")
{
    // A quarter arc of radius 2 mm about (0,2): it starts at (0,0) (angle
    // 270 deg) and ends at the next vertex (2,2) (angle 0 deg), so the file
    // states SA 270 and EA 0. The rest of the ring is straight.
    const QString good =
        QStringLiteral("|KIND0=1|VX0=0mm|VY0=0mm|CX0=0mm|CY0=2mm|R0=2mm|SA0=270|EA0=0|"
                       "KIND1=0|VX1=2mm|VY1=2mm|"
                       "KIND2=0|VX2=2mm|VY2=4mm|"
                       "KIND3=0|VX3=-2mm|VY3=4mm|");
    auto frame = [](const QString& text) {
        QByteArray data;
        const quint32 len = quint32(text.toLatin1().size());
        for (int i = 0; i < 4; ++i)
            data.append(char((len >> (8 * i)) & 0xFF));
        data.append(text.toLatin1());
        return data;
    };

    const altium::Board6Info ok = altium::readBoard6(frame(good));
    REQUIRE(ok.outline.ok);
    CHECK(ok.outline.arcs == 1);
    // 4 stated vertices (no repeated close here) + 15 interior points of the arc
    CHECK(ok.outline.vertices.size() == 4 + 15);

    // The same arc with a centre that is NOT at R from its ends: refused, and
    // the sentence names the vertex and the numbers.
    QString bad = good;
    bad.replace(QStringLiteral("CX0=0mm"), QStringLiteral("CX0=5mm"));
    const altium::Board6Info refused = altium::readBoard6(frame(bad));
    CHECK_FALSE(refused.outline.ok);
    CHECK(refused.outline.error.contains(QLatin1String("ARC")));
    CHECK(refused.outline.error.contains(QLatin1String("vertex 0")));
}

TEST_CASE("board6: a stream without a polygon answers a sentence, not a zero", "[pcb3d]")
{
    const altium::Board6Info empty = altium::readBoard6(QByteArray());
    CHECK_FALSE(empty.outline.ok);
    CHECK(empty.outline.error.contains(QLatin1String("no record")));

    QByteArray header;
    const QByteArray props = QByteArrayLiteral("|LAYER=UNKNOWN|VERSION=5.01|");
    const quint32 len = quint32(props.size());
    for (int i = 0; i < 4; ++i)
        header.append(char((len >> (8 * i)) & 0xFF));
    header.append(props);
    const altium::Board6Info noRing = altium::readBoard6(header);
    CHECK_FALSE(noRing.outline.ok);
    CHECK(noRing.outline.error.contains(QLatin1String("vertex")));
}

// ---------------------------------------------------------------------------
// 2. The composition — exact boxes, hand-computed
// ---------------------------------------------------------------------------

TEST_CASE("pcb3d: substrate and both sides land on the boxes the pads state", "[pcb3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString step = dir.filePath(QStringLiteral("box.step"));
    REQUIRE(writeBoxStep(step, 2.0, 3.0, 1.0));

    Rig rig;
    // A 10 x 8 mm board, 1.6 mm thick (stated as a stack of one 1.6 mm core).
    const QJsonArray ring{QJsonArray{0, 0}, QJsonArray{10, 0}, QJsonArray{10, 8},
                          QJsonArray{0, 8}};
    rig.doc.setPcbBoard(boardObject(ring, QJsonArray{1.6}, {QStringLiteral("Core")}));
    rig.doc.setPcbComponents(componentsObject({
        {QStringLiteral("U1"), QStringLiteral("BOX2X3"), 1, 2.0, 2.0, 0.0},
        {QStringLiteral("U2"), QStringLiteral("BOX2X3"), 32, 6.0, 3.0, 90.0},
    }));

    // The library: one footprint whose model is the 2x3x1 box above.
    const QString modPath = dir.filePath(QStringLiteral("BOX2X3.kicad_mod"));
    REQUIRE(writeText(modPath, modText(QStringLiteral("BOX2X3"), QStringLiteral("box.step"), 0.0)));
    REQUIRE(rig.run(QStringLiteral("IMPORTKICADMOD %1 %2")
                        .arg(modPath, dir.filePath(QStringLiteral("BOX2X3.vkd"))))
                .ok);
    LibraryRoot root(dir.path());

    const QString digestBefore = queryjson::documentDigest(rig.doc);
    std::unique_ptr<Document> assembly;
    const pcb::Board3dOptions options;
    const pcb::Board3dReport r = pcb::buildBoard3d(rig.doc, options, &assembly);

    REQUIRE(r.ok);
    CHECK(r.hasOutline);
    CHECK(r.outlineVertices == 4);
    CHECK(r.outlineAreaMm2 == Approx(80.0).margin(1e-9));
    CHECK(r.thicknessMm == Approx(1.6).margin(1e-9));
    CHECK(r.thicknessSource.contains(QLatin1String("stack")));
    // The substrate: the ring extruded DOWN from z = 0 (the plane the 2D view
    // draws), and volume = area x thickness.
    checkBox(r.substrateBox, 0.0, 0.0, -1.6, 10.0, 8.0, 0.0);
    CHECK(r.substrateVolumeMm3 == Approx(128.0).margin(1e-6));
    CHECK(r.expectedVolumeMm3 == Approx(128.0).margin(1e-6));

    REQUIRE(r.components == 2);
    REQUIRE(r.placed == 2);
    CHECK(r.bottomSide == 1);
    REQUIRE(r.rows.size() == 2);

    // U1, top side, rotation 0: the box stands on z = 0 exactly where its
    // footprint frame says ([0,2]x[0,3] translated by (2,2)).
    CHECK(r.rows[0].designator == QLatin1String("U1"));
    CHECK(r.rows[0].state == QLatin1String("placed"));
    checkBox(r.rows[0].box, 2.0, 2.0, 0.0, 4.0, 5.0, 1.0);
    CHECK(r.rows[0].sinkMm == 0.0);
    CHECK(r.rows[0].gapMm == 0.0);

    // U2, bottom side, rotation 90: turned OVER about X (y -> -y, z -> -z)
    // BEFORE the rotation, then placed at (6,3). Point (x,y,z) lands at
    // (6 + y, 3 + x, -z), so the box [0,2]x[0,3]x[0,1] becomes
    // x [6,9] y [3,5] z [-1,0] — computed here by hand, not read back.
    CHECK(r.rows[1].designator == QLatin1String("U2"));
    CHECK(r.rows[1].state == QLatin1String("placed"));
    checkBox(r.rows[1].box, 6.0, 3.0, -1.0, 9.0, 5.0, 0.0);
    CHECK(r.rows[1].sinkMm == 0.0);

    // The assembly box covers the substrate and both bodies.
    checkBox(r.assemblyBox, 0.0, 0.0, -1.6, 10.0, 8.0, 1.0, 1e-6);

    // THE DOCUMENT DID NOT MOVE: a view, not a mutation.
    CHECK(queryjson::documentDigest(rig.doc) == digestBefore);
    CHECK(rig.doc.entityCount() == 0);

    // The assembly owns the solids: the substrate + one per placed body.
    REQUIRE(assembly);
    CHECK(assembly->entityCount() == 3);
}

TEST_CASE("pcb3d: a body that would enter the board is NAMED with its depth", "[pcb3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    REQUIRE(writeBoxStep(dir.filePath(QStringLiteral("box.step")), 2.0, 3.0, 1.0));

    Rig rig;
    const QJsonArray ring{QJsonArray{0, 0}, QJsonArray{10, 0}, QJsonArray{10, 8},
                          QJsonArray{0, 8}};
    rig.doc.setPcbBoard(boardObject(ring, QJsonArray{1.6}, {QStringLiteral("Core")}));
    rig.doc.setPcbComponents(componentsObject({
        // SINK has its model offset 0.2 mm DOWN, so the body starts inside the
        // board (-0.2 .. 0.8); NOMODEL states a footprint the library holds
        // without a 3D reference; ABSENT names nothing the library has.
        {QStringLiteral("U1"), QStringLiteral("SINK"), 1, 2.0, 2.0, 0.0},
        {QStringLiteral("U2"), QStringLiteral("NOMODEL"), 1, 5.0, 2.0, 0.0},
        {QStringLiteral("U3"), QStringLiteral("ABSENT"), 1, 8.0, 2.0, 0.0},
    }));

    const QString modPath = dir.filePath(QStringLiteral("SINK.kicad_mod"));
    REQUIRE(writeText(modPath, modText(QStringLiteral("SINK"), QStringLiteral("box.step"), -0.2)));
    REQUIRE(rig.run(QStringLiteral("IMPORTKICADMOD %1 %2")
                        .arg(modPath, dir.filePath(QStringLiteral("SINK.vkd"))))
                .ok);
    const QString plainPath = dir.filePath(QStringLiteral("NOMODEL.kicad_mod"));
    REQUIRE(writeText(plainPath,
                      QStringLiteral("(footprint \"NOMODEL\" (version 20221018) (generator pcbnew)\n"
                                     "  (layer \"F.Cu\")\n  (attr smd)\n"
                                     "  (pad \"1\" smd rect (at 0 0) (size 0.6 0.6) (layers \"F.Cu\"))\n)\n")));
    REQUIRE(rig.run(QStringLiteral("IMPORTKICADMOD %1 %2")
                        .arg(plainPath, dir.filePath(QStringLiteral("NOMODEL.vkd"))))
                .ok);
    LibraryRoot root(dir.path());

    const pcb::Board3dReport r = pcb::buildBoard3d(rig.doc, pcb::Board3dOptions{});
    REQUIRE(r.ok);
    CHECK(r.components == 3);
    CHECK(r.placed == 1);
    CHECK(r.withoutModel == 1);
    CHECK(r.missingFootprint == 1);
    CHECK(r.withoutModelDesignators == QStringList{QStringLiteral("U2")});
    CHECK(r.missingFootprintDesignators == QStringList{QStringLiteral("U3")});

    // The sink is signalled, with its depth, and the body is NOT moved.
    CHECK(r.overlapping == 1);
    CHECK(r.overlappingDesignators == QStringList{QStringLiteral("U1")});
    CHECK(r.rows[0].sinkMm == Approx(0.2).margin(1e-6));
    checkBox(r.rows[0].box, 2.0, 2.0, -0.2, 4.0, 5.0, 0.8);
}

TEST_CASE("pcb3d: a document with no outline is refused by name", "[pcb3d]")
{
    Rig rig;
    const pcb::Board3dReport r = pcb::buildBoard3d(rig.doc, pcb::Board3dOptions{});
    CHECK_FALSE(r.ok);
    CHECK(r.error.contains(QLatin1String("no board outline")));
    CHECK(r.error.contains(QLatin1String("refuses to invent")));
}

TEST_CASE("pcb3d: the thickness is the stated one when the session overrides it", "[pcb3d]")
{
    Rig rig;
    const QJsonArray ring{QJsonArray{0, 0}, QJsonArray{10, 0}, QJsonArray{10, 8},
                          QJsonArray{0, 8}};
    rig.doc.setPcbBoard(boardObject(ring, QJsonArray{1.6}, {QStringLiteral("Core")}));

    pcb::Board3dOptions options;
    options.thicknessMm = 2.4;
    const pcb::Board3dReport r = pcb::buildBoard3d(rig.doc, options);
    REQUIRE(r.ok);
    CHECK(r.thicknessMm == Approx(2.4).margin(1e-9));
    CHECK(r.stackThicknessMm == Approx(1.6).margin(1e-9));
    CHECK(r.substrateVolumeMm3 == Approx(80.0 * 2.4).margin(1e-6));
    // The difference is NAMED, not smoothed.
    bool named = false;
    for (const QString& w : r.warnings)
        if (w.contains(QLatin1String("1.600000")) && w.contains(QLatin1String("2.400000")))
            named = true;
    CHECK(named);
}

// ---------------------------------------------------------------------------
// 3. The real board — skipped when the reference .PcbDoc is not on this machine
// ---------------------------------------------------------------------------

TEST_CASE("pcb3d: S5M0PCBA1 states its own contour and stack, and the board is not moved",
          "[pcb3d]")
{
    const QString path =
        QStringLiteral("/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc");
    if (!QFileInfo::exists(path))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");

    const PcbDocImportResult imp = importPcbDoc(path);
    REQUIRE(imp.ok);
    REQUIRE(imp.document);
    // Board6: 13 stated vertices, the 13th closing the ring, all segments.
    CHECK(imp.stats.boardOutlineVertices == 12);
    CHECK(imp.stats.boardOutlineArcs == 0);
    // 1.4 + 12.6 + 1.4 + 0.4 + 0.4 mil = 16.2 mil = 0.41148 mm
    CHECK(imp.stats.boardThicknessMm == Approx(0.41148).margin(1e-9));
    CHECK(imp.stats.boardStackLayers == 5);
    REQUIRE(imp.document->hasPcbBoard());

    // An empty library: every component is "no footprint", which is this
    // machine's shipped state and makes the count deterministic.
    QTemporaryDir empty;
    REQUIRE(empty.isValid());
    LibraryRoot root(empty.path());

    const QString digestBefore = queryjson::documentDigest(*imp.document);
    const pcb::Board3dReport r = pcb::buildBoard3d(*imp.document, pcb::Board3dOptions{});
    REQUIRE(r.ok);
    CHECK(r.outlineVertices == 12);
    CHECK(r.outlineAreaMm2 == Approx(3756.0).margin(1e-3)); // the stepped T, not its bbox
    checkBox(r.substrateBox, 85.0, 10.0, -0.41148, 175.0, 60.0, 0.0, 1e-4);
    CHECK(r.substrateVolumeMm3 == Approx(r.expectedVolumeMm3).margin(1e-3));
    CHECK(r.components == 49);
    // No footprint the shipped library carries states a 3D model, so nothing
    // can be placed from it; every component is accounted for by name, none
    // silently dropped.
    CHECK(r.placed == 0);
    CHECK(r.missingFootprint + r.withoutModel + r.unreadable == 49);
    CHECK(r.missingFootprintDesignators.contains(QStringLiteral("L_AVG")));
    CHECK(r.bottomSide == 4);
    CHECK(r.bottomDesignators.contains(QStringLiteral("D8")));
    CHECK(queryjson::documentDigest(*imp.document) == digestBefore);
}

TEST_CASE("pcb3d: S5M0PCBB1's rounded outline composes (4 arcs, 1.60144 mm of stack)", "[pcb3d]")
{
    // The SECOND reference board is the arc case: its Board6 states 19 segments
    // and 4 arcs. Each arc is accepted only after its centre, radius and angles
    // are checked against its two ends, then flattened — the composition is the
    // same code path as a straight outline, with 82 vertices to extrude.
    const QString path = QStringLiteral("/home/lex/computer/pcbdoc-ref/S5M0PCBB1.PcbDoc");
    if (!QFileInfo::exists(path))
        SKIP("S5M0PCBB1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const PcbDocImportResult imp = importPcbDoc(path);
    REQUIRE(imp.ok);
    REQUIRE(imp.document);
    CHECK(imp.stats.boardOutlineArcs == 4);
    CHECK(imp.stats.boardOutlineVertices == 82); // 19 segments + 4 x 16 + closing

    QTemporaryDir empty;
    REQUIRE(empty.isValid());
    LibraryRoot root(empty.path());

    const pcb::Board3dReport r = pcb::buildBoard3d(*imp.document, pcb::Board3dOptions{});
    REQUIRE(r.ok);
    CHECK(r.outlineArcs == 4);
    checkBox(r.substrateBox, 89.0, 77.0, -1.60144, 187.0, 130.0, 0.0, 1e-4);
    // A REAL 1.6 mm board (1.51 mm of FR-4 core), unlike the thin PCBA1.
    CHECK(r.thicknessMm == Approx(1.60144).margin(1e-9));
    CHECK(r.substrateVolumeMm3 == Approx(r.expectedVolumeMm3).margin(1e-3));
    CHECK(r.components == 36);
    CHECK(r.bottomSide == 13);
}

TEST_CASE("pcb3d: S5M0PCBA1's bottom parts are turned over (measured on the file's own pads)",
          "[pcb3d]")
{
    const QString path =
        QStringLiteral("/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc");
    if (!QFileInfo::exists(path))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    const PcbDocImportResult imp = importPcbDoc(path);
    REQUIRE(imp.ok);
    REQUIRE(imp.document);

    // THE CONVENTION, measured on the board itself: LED_1655 sits three times —
    // D7 on top at rotation 180, D8 and D9 on the bottom at rotation 90. In the
    // footprint frame the bottom pads are the top pads with Y NEGATED, which is
    // a half-turn about X. This test re-derives that from the pads the document
    // actually carries, so the composition's transform is checked against the
    // board, not against a comment.
    struct Pad {
        QString designator;
        QString pad;
        double x = 0.0;
        double y = 0.0;
    };
    std::vector<Pad> pads;
    for (const EntityId id : imp.document->drawOrder()) {
        const Entity* e = imp.document->entity(id);
        if (!e || e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        const BBox2d b = e->bounds(); // a pad is a polyline OR a circle
        pads.push_back(Pad{e->extra().value(QStringLiteral("pcb.comp")).toString(),
                           e->extra().value(QStringLiteral("pcb.pad")).toString(),
                           (b.min.x + b.max.x) * 0.5, (b.min.y + b.max.y) * 0.5});
    }
    REQUIRE(pads.size() == 202);

    // Origin and rotation of each LED, from the component table.
    auto componentOf = [&imp](const QString& ref, Vec2d& origin, double& rot, int& layer) {
        for (const QJsonValue& v :
             imp.document->pcbComponents().value(QStringLiteral("components")).toArray()) {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("designator")).toString() != ref)
                continue;
            origin = Vec2d{o.value(QStringLiteral("x")).toDouble(),
                           o.value(QStringLiteral("y")).toDouble()};
            rot = o.value(QStringLiteral("rotation")).toDouble();
            layer = o.value(QStringLiteral("altiumLayer")).toInt();
            return true;
        }
        return false;
    };
    auto footprintFrame = [&pads](const QString& ref, Vec2d origin, double rotDeg) {
        QHash<QString, Vec2d> out;
        const double a = -rotDeg * M_PI / 180.0; // de-rotate into the footprint frame
        for (const Pad& p : pads) {
            if (p.designator != ref)
                continue;
            const double dx = p.x - origin.x;
            const double dy = p.y - origin.y;
            out.insert(p.pad,
                       Vec2d{dx * std::cos(a) - dy * std::sin(a),
                             dx * std::sin(a) + dy * std::cos(a)});
        }
        return out;
    };

    Vec2d d7o, d8o, d9o;
    double d7r = 0.0, d8r = 0.0, d9r = 0.0;
    int d7l = 0, d8l = 0, d9l = 0;
    REQUIRE(componentOf(QStringLiteral("D7"), d7o, d7r, d7l));
    REQUIRE(componentOf(QStringLiteral("D8"), d8o, d8r, d8l));
    REQUIRE(componentOf(QStringLiteral("D9"), d9o, d9r, d9l));
    CHECK(d7l == 1);
    CHECK(d8l == 32);
    CHECK(d9l == 32);

    const auto top = footprintFrame(QStringLiteral("D7"), d7o, d7r);
    const auto bottom = footprintFrame(QStringLiteral("D8"), d8o, d8r);
    REQUIRE(top.size() == 4);
    REQUIRE(bottom.size() == 4);
    for (const QString& pad : top.keys()) {
        REQUIRE(bottom.contains(pad));
        // The SAME pad, in the same frame: x agrees, y is negated. The margin
        // is 1e-3 mm on purpose: the file states 1/10 000 mil (2.54e-5 mm) and
        // the pad centre is the middle of a box, so 46 nm of rounding is
        // expected — the claim is the SIGN of y, not the nanometre.
        CHECK(bottom.value(pad).x == Approx(top.value(pad).x).margin(1e-3));
        CHECK(bottom.value(pad).y == Approx(-top.value(pad).y).margin(1e-3));
    }
    // And D9 repeats D8's footprint frame — a per-part accident would not.
    const auto bottom9 = footprintFrame(QStringLiteral("D9"), d9o, d9r);
    for (const QString& pad : bottom.keys())
        CHECK(bottom9.value(pad).x == Approx(bottom.value(pad).x).margin(1e-3));
}
