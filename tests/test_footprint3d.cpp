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

#include <BRepPrimAPI_MakeBox.hxx>

#include "cmd/CommandProcessor.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "io/NativeStore.h"
#include "io/StepIo.h"
#include "io/altium/PcbLibBlock.h"
#include "io/altium/PcbLibIo.h"
#include "pcb/Footprint3d.h"
#include "pcb/FootprintLib.h"
#include "solid/SolidEntity.h"

// LIB-5 — THE 3D BODY OF A FOOTPRINT: the reference, the load, the placement.
//
// Three claims are locked here, and each one is a way the feature could be a
// lie:
//
//  1. THE PLACEMENT IS THE ONE THE FOOTPRINT STATES. A 2x3x1 mm box, scaled 2,
//     rotated 90 deg about Z and offset by (10, 20, 0), must land on EXACTLY
//     x[4,10] y[20,24] z[0,2] — computed by hand in the test, not read back from
//     the code that produced it.
//  2. THE HEIGHT CHECK SIGNALS, NEVER CORRECTS. Declared 2.0 mm against a 2.0 mm
//     model agrees; declared 1.0 mm is BEYOND the written tolerance and says so,
//     and the model is still measured and still placed.
//  3. "NO MODEL" IS AN ANSWER. A footprint without a reference is not an error:
//     `stated == false`, and the footprint stays a footprint (FOOTLIB still
//     lists it, FOOTPRINT still pours it).
//
// Plus the REAL part: SOT230P700X180-4N out of LDL1117S50R_.IntLib, whose
// embedded zlib STEP stream is inflated by IMPORTPCBLIB and then loaded by
// FOOTPRINT3D — the vendor's declared HEIGHT (1.8 mm) against the vendor's own
// body, measured in the footprint frame.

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
    QString joinedMessages() const
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out.join(QLatin1Char('\n'));
    }
};

// The 3D model of the unit tests: a box, written as a real STEP file through the
// project's own exporter (so the reader under test is the one a user has).
bool writeBoxStep(const QString& path, double dx, double dy, double dz)
{
    Document doc;
    {
        // addEntity requires an open transaction (the journal's choke point).
        TransactionScope tx(doc, QStringLiteral("box"));
        doc.addEntity(std::make_unique<SolidEntity>(BRepPrimAPI_MakeBox(dx, dy, dz).Solid()));
        tx.commit();
    }
    const StepResult r = exportStep(doc, path);
    return r.ok && QFileInfo::exists(path);
}

pcb::FootprintEntry entryNamed(const QString& name, const QString& file, double heightMm)
{
    pcb::FootprintEntry e;
    e.name = name;
    e.file = file;
    e.heightMm = heightMm;
    return e;
}

int bodiesOf(const Document& doc, const QString& designator = QString())
{
    int n = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.body3d")).toString().isEmpty())
            continue;
        if (!designator.isEmpty()
            && e->extra().value(QStringLiteral("pcb.comp")).toString() != designator)
            continue;
        ++n;
    }
    return n;
}

// VIKICAD_FOOTPRINTS for the duration of a case: the commands scan the library,
// and a test must never depend on what the shipped one happens to hold.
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

} // namespace

TEST_CASE("footprint3d: the model is placed with the footprint's own scale, rotation and offset",
          "[footprint3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString step = dir.filePath(QStringLiteral("box.step"));
    REQUIRE(writeBoxStep(step, 2.0, 3.0, 1.0));

    pcb::FootprintEntry e = entryNamed(QStringLiteral("TESTMOD"), dir.filePath(QStringLiteral("TESTMOD.vkd")), 2.0);
    e.model.path = QStringLiteral("box.step");
    e.model.scaleX = e.model.scaleY = e.model.scaleZ = 2.0;
    e.model.rotateZ = 90.0;
    e.model.offsetX = 10.0;
    e.model.offsetY = 20.0;
    e.model.source = QStringLiteral("test");

    const pcb::FootprintModelReport r = pcb::loadFootprintModel(nullptr, e);
    INFO(r.error.toStdString());
    REQUIRE(r.ok);
    CHECK(r.stated);
    CHECK(r.solids == 1);
    CHECK(r.resolvedPath == QDir::cleanPath(step));

    // 2x3x1 -> x2 = 4x6x2, rotZ +90 => x[-6,0] y[0,4], offset (10,20) =>
    // x[4,10] y[20,24] z[0,2]. Hand-computed, not read back.
    CHECK(r.modelBox.xMin == Approx(4.0).margin(1e-6));
    CHECK(r.modelBox.xMax == Approx(10.0).margin(1e-6));
    CHECK(r.modelBox.yMin == Approx(20.0).margin(1e-6));
    CHECK(r.modelBox.yMax == Approx(24.0).margin(1e-6));
    CHECK(r.modelBox.zMin == Approx(0.0).margin(1e-6));
    CHECK(r.modelBox.zMax == Approx(2.0).margin(1e-6));
    CHECK(r.modelBox.width() == Approx(6.0).margin(1e-6));
    CHECK(r.modelBox.depth() == Approx(4.0).margin(1e-6));
    CHECK(r.modelBox.height() == Approx(2.0).margin(1e-6));

    // The declared height matches the model's Z extent: no signal.
    CHECK(r.heightAgrees);
    CHECK(r.heightDeltaMm == Approx(0.0).margin(1e-6));
    for (const QString& w : r.warnings)
        CHECK(w.contains(QLatin1String("height")) == false);
}

TEST_CASE("footprint3d: a declared height beyond the written tolerance is SIGNALLED, not corrected",
          "[footprint3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString step = dir.filePath(QStringLiteral("box.step"));
    REQUIRE(writeBoxStep(step, 2.0, 3.0, 1.0));

    pcb::FootprintEntry e = entryNamed(QStringLiteral("SHORTY"), dir.filePath(QStringLiteral("SHORTY.vkd")), 1.0);
    e.model.path = QStringLiteral("box.step");

    const pcb::FootprintModelReport r = pcb::loadFootprintModel(nullptr, e, 0.25);
    INFO(r.error.toStdString());
    REQUIRE(r.ok);
    CHECK(r.heightAgrees); // 1.0 mm declared, 1.0 mm measured
    CHECK(r.modelHeightMm == Approx(1.0).margin(1e-6));
    CHECK(r.heightDeltaMm == Approx(0.0).margin(1e-6));

    // Now a real disagreement: the footprint declares 2 mm and the body is 1.
    pcb::FootprintEntry taller = e;
    taller.heightMm = 2.0;
    const pcb::FootprintModelReport r2 = pcb::loadFootprintModel(nullptr, taller, 0.25);
    REQUIRE(r2.ok);
    CHECK_FALSE(r2.heightAgrees);
    CHECK(r2.heightDeltaMm == Approx(-1.0).margin(1e-6));
    REQUIRE(!r2.warnings.isEmpty());
    const QString joined = r2.warnings.join(QLatin1Char('\n'));
    CHECK(joined.contains(QLatin1String("SIGNALLED")));
    CHECK(joined.contains(QLatin1String("not corrected")));
    // SIGNALLED means measured: the box is still there.
    CHECK(r2.modelBox.height() == Approx(1.0).margin(1e-6));
}

TEST_CASE("footprint3d: the model file's absence is a NAMED refusal, and so is a variable path",
          "[footprint3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    pcb::FootprintEntry missing =
        entryNamed(QStringLiteral("GONE"), dir.filePath(QStringLiteral("GONE.vkd")), 1.0);
    missing.model.path = QStringLiteral("nowhere.step");
    const pcb::FootprintModelReport r = pcb::loadFootprintModel(nullptr, missing);
    CHECK(r.stated);
    CHECK_FALSE(r.ok);
    CHECK(r.error.contains(QLatin1String("does not exist")));
    CHECK(r.error.contains(QLatin1String("nowhere.step")));

    // A KiCad variable is NOT guessed: the reference is carried verbatim and the
    // load refuses by name, because a guessed path is not the model.
    pcb::FootprintEntry variable =
        entryNamed(QStringLiteral("VARK"), dir.filePath(QStringLiteral("VARK.vkd")), 1.0);
    variable.model.path = QStringLiteral("${KICAD9_3DMODEL_DIR}/Lib/part.step");
    const pcb::FootprintModelReport r2 = pcb::loadFootprintModel(nullptr, variable);
    CHECK_FALSE(r2.ok);
    CHECK(r2.error.contains(QLatin1String("variable")));

    QString resolved;
    QString why;
    CHECK_FALSE(pcb::resolveFootprintModel(variable, resolved, &why));
    CHECK(why.contains(QLatin1String("${KICAD9_3DMODEL_DIR}")));
}

TEST_CASE("footprint3d: a footprint with no model answers 'no model' and stays a footprint",
          "[footprint3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    pcb::FootprintEntry e =
        entryNamed(QStringLiteral("NOMODEL"), dir.filePath(QStringLiteral("NOMODEL.vkd")), 0.5);

    const pcb::FootprintModelReport r = pcb::loadFootprintModel(nullptr, e);
    CHECK_FALSE(r.stated);
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.placed);
    CHECK(r.error.contains(QLatin1String("states no 3D model")));
    CHECK(r.error.contains(QLatin1String("stays usable")));

    // The money quote: the SHIPPED footprint R_0603 states none, and the whole
    // library machinery keeps working — FOOTLIB and FOOTPRINT do not care.
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    const pcb::FootprintEntry* shipped = pcb::findFootprint(lib, QStringLiteral("R_0603"));
    REQUIRE(shipped != nullptr);
    CHECK_FALSE(shipped->model.stated());
    CHECK(pcb::loadFootprint(*shipped).ok);
}

TEST_CASE("footprint3d: bodies land at the component's origin and rotation, twice is replaced, "
          "one UNDO takes it back",
          "[footprint3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString step = dir.filePath(QStringLiteral("box.step"));
    REQUIRE(writeBoxStep(step, 2.0, 3.0, 1.0));

    Rig rig;
    QJsonObject table;
    table[QStringLiteral("version")] = 1;
    table[QStringLiteral("components")] = QJsonArray{QJsonObject{
        {QStringLiteral("designator"), QStringLiteral("U1")},
        {QStringLiteral("pattern"), QStringLiteral("PLACED")},
        {QStringLiteral("layer"), QStringLiteral("PCB_Cu_Top")},
        {QStringLiteral("altiumLayer"), 1},
        {QStringLiteral("x"), 100.0},
        {QStringLiteral("y"), 50.0},
        {QStringLiteral("rotation"), 90.0},
    }};
    rig.doc.setPcbComponents(table);
    const qint64 before = qint64(rig.doc.entityCount());

    pcb::FootprintEntry e = entryNamed(QStringLiteral("PLACED"), dir.filePath(QStringLiteral("PLACED.vkd")), 1.0);
    e.model.path = QStringLiteral("box.step");

    const pcb::FootprintModelReport r = pcb::loadFootprintModel(&rig.doc, e);
    INFO(r.error.toStdString());
    REQUIRE(r.ok);
    REQUIRE(r.placements.size() == 1);
    const pcb::FootprintBodyPlacement& p = r.placements.front();
    CHECK(p.designator == QStringLiteral("U1"));
    CHECK(p.solids == 1);
    CHECK(r.entitiesAdded == 1);
    CHECK(r.entitiesRemoved == 0);
    CHECK(r.placed);
    CHECK(bodiesOf(rig.doc, QStringLiteral("U1")) == 1);

    // The body is the box, rotated 90 deg about Z and moved to (100,50):
    // x[0,2] y[0,3] -> rotZ90 x[-3,0] y[0,2] -> +(100,50) = x[97,100] y[50,52].
    CHECK(p.worldBox.xMin == Approx(97.0).margin(1e-6));
    CHECK(p.worldBox.xMax == Approx(100.0).margin(1e-6));
    CHECK(p.worldBox.yMin == Approx(50.0).margin(1e-6));
    CHECK(p.worldBox.yMax == Approx(52.0).margin(1e-6));
    const SolidEntity* body = nullptr;
    for (const EntityId id : rig.doc.drawOrder())
        if (const auto* s = dynamic_cast<const SolidEntity*>(rig.doc.entity(id)))
            body = s;
    REQUIRE(body != nullptr);
    CHECK(body->component == QStringLiteral("U1"));
    CHECK(body->extra().value(QStringLiteral("pcb.body3d")).toString()
          == QDir::cleanPath(step));
    CHECK(body->extra().value(QStringLiteral("pcb.role")).toString().isEmpty()); // not copper

    // PLACING AGAIN REPLACES: same body count, one entity removed and one added.
    const pcb::FootprintModelReport r2 = pcb::loadFootprintModel(&rig.doc, e);
    REQUIRE(r2.ok);
    CHECK(r2.entitiesRemoved == 1);
    CHECK(r2.entitiesAdded == 1);
    CHECK(bodiesOf(rig.doc, QStringLiteral("U1")) == 1);
    CHECK(qint64(rig.doc.entityCount()) == before + 1);

    // UNDO #1 puts the REPLACED body back, UNDO #2 removes the placement
    // entirely: one placement is one transaction.
    CHECK_FALSE(rig.doc.undo().isEmpty());
    CHECK(bodiesOf(rig.doc, QStringLiteral("U1")) == 1);
    CHECK_FALSE(rig.doc.undo().isEmpty());
    CHECK(bodiesOf(rig.doc) == 0);
    CHECK(qint64(rig.doc.entityCount()) == before);
}

TEST_CASE("footprint3d: FOOTPRINT3D answers 'no model', measures, and refuses a bad file — by name",
          "[footprint3d]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    LibraryRoot root(dir.path());

    // A footprint without a model: the command answers, it does not fail.
    {
        Rig rig;
        const auto res = rig.run(QStringLiteral("FOOTPRINT3D R_0603"));
        INFO(rig.joinedMessages().toStdString());
        CHECK(res.ok);
        CHECK(rig.joinedMessages().contains(QLatin1String("no model")));
    }

    // A footprint whose reference points at nothing: REFUSED, and the sentence
    // names the file it looked for.
    {
        Document doc;
        BlockDef* block = doc.createBlock(QStringLiteral("BROKEN"), Vec2d{0.0, 0.0});
        QJsonObject bag;
        bag[QStringLiteral("name")] = QStringLiteral("BROKEN");
        bag[QStringLiteral("height_mm")] = 1.0;
        pcb::FootprintModelRef ref;
        ref.path = QStringLiteral("missing.step");
        bag[QStringLiteral("model")] = pcb::footprintModelMeta(ref);
        block->meta[QString::fromLatin1(pcb::kBlockMetaKey)] = bag;
        QString saveError;
        REQUIRE(NativeStore::save(doc, dir.filePath(QStringLiteral("BROKEN.vkd")), saveError));

        Rig rig;
        rig.run(QStringLiteral("FOOTPRINT3D BROKEN"));
        INFO(rig.joinedMessages().toStdString());
        CHECK(rig.joinedMessages().contains(QLatin1String("REFUSED")));
        CHECK(rig.joinedMessages().contains(QLatin1String("missing.step")));
    }
}

TEST_CASE("footprint3d: the real SOT230 of LDL1117S50R_.IntLib loads its embedded STEP and "
          "measures 1.800 mm",
          "[footprint3d][ref]")
{
    const QString intLib =
        QStringLiteral("/mnt/ssd120/LSB/_3_Ressources/25-PCB_Desing/Library_and_schematic/"
                       "ALTIUM/Composantes_Telecharges/LDL1117S50R_.IntLib");
    if (!QFile::exists(intLib))
        SKIP("LDL1117S50R_.IntLib is not on this machine (vault mount absent)");

    const PcbLibLibrary lib = readPcbLib(intLib);
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    const PcbLibFootprint* fp = lib.find(QStringLiteral("SOT230P700X180-4N"));
    REQUIRE(fp != nullptr);
    REQUIRE(fp->models.size() == 1);
    CHECK(fp->models.front().name == QStringLiteral("step_temp.STEP"));
    CHECK(fp->models.front().streamCompressed);

    // The bridge carries the reference into the block's metadata — that is what
    // a native .vkd can hold.
    BlockDef block;
    const PcbLibBlockResult built = buildPcbLibBlock(*fp, block);
    INFO(built.error.toStdString());
    REQUIRE(built.ok);
    pcb::FootprintEntry entry;
    QString metaError;
    REQUIRE(pcb::footprintMeta(block.meta, entry, &metaError));
    CHECK(entry.model.stated());
    CHECK(entry.model.path == QStringLiteral("step_temp.STEP"));
    CHECK(entry.model.source == QStringLiteral("pcblib"));
    CHECK(entry.model.rotateX == Approx(90.0).margin(1e-9));
    CHECK(entry.model.embedded);
    CHECK(entry.model.id == fp->models.front().id);
    CHECK(entry.heightMm == Approx(1.8).margin(0.01));

    // The body inflates and lands beside the document, as IMPORTPCBLIB writes it.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    QByteArray body;
    QString inflateError;
    REQUIRE(inflatePcbLibModelBody(fp->models.front(), body, &inflateError));
    CHECK(body.size() == 162298); // measured on this file
    CHECK(body.startsWith("ISO-10303-21"));
    const QString stepPath = dir.filePath(QStringLiteral("sot230.step"));
    {
        QFile out(stepPath);
        REQUIRE(out.open(QIODevice::WriteOnly));
        out.write(body);
    }
    entry.file = dir.filePath(QStringLiteral("SOT230P700X180-4N.vkd"));
    entry.model.path = QStringLiteral("sot230.step");

    const pcb::FootprintModelReport r = pcb::loadFootprintModel(nullptr, entry);
    INFO(r.error.toStdString());
    REQUIRE(r.ok);
    CHECK(r.solids == 6);
    // Measured on the vendor's own body, in the footprint frame (rotX 90):
    // 6.998 x 6.500 mm of outline and exactly the declared 1.8 mm of height.
    CHECK(r.modelBox.width() == Approx(6.998).margin(2e-3));
    CHECK(r.modelBox.depth() == Approx(6.500).margin(2e-3));
    CHECK(r.modelHeightMm == Approx(1.800).margin(2e-3));
    CHECK(r.statedHeightMm == Approx(1.8).margin(0.01));
    CHECK(r.heightAgrees);
    CHECK(std::abs(r.heightDeltaMm) < 0.01);
}
