#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "io/DwgNativeReader.h"
#include "io/DxfImporter.h"

using namespace viki;
using Catch::Approx;

// The native R2000 reader (docs/DWG_NATIF.md, palier P1) against a versioned
// 1,2 Ko AC1015 DWG produced by GNU LibreDWG's dxf2dwg from a hand-written DXF:
// three LINE, a CIRCLE, an ARC, a closed LWPOLYLINE and two TEXT on the layers
// 0/MUR/COTE. Small enough to live in the tree, and written by the same tool
// chain as the corpus rewrites, so the fixture exercises what the acceptance
// bench exercises.
namespace {

QString goldenDwg(const char* name)
{
    return QStringLiteral(VIKICAD_GOLDEN_DIR "/dwg/") + QLatin1String(name);
}

// The real corpus lives outside the tree (docs/DWG_NATIF.md §2). The case is
// SKIPped when the folder is absent, like the other [ref] cases.
QString dwgRefFile(const QString& name)
{
    return QDir(QStringLiteral("/mnt/ssd120/ConceptsVariables/Concepts Variables/"
                               "11-TPlants/DATA/exemples/Autocad_donnees/"
                               "base de donnee/Fond de plan MTL"))
        .filePath(name);
}

} // namespace

TEST_CASE("native R2000 reader decodes a real AC1015 file", "[dwg][native]")
{
    const QString path = goldenDwg("native-mini.dwg");
    REQUIRE(QFile::exists(path));

    REQUIRE(dwgNativeVersion(path) == QLatin1String("AC1015"));
    REQUIRE(dwgNativeHandles(path));

    const DwgNativeResult r = importDwgNative(path);
    REQUIRE(r.ok);
    REQUIRE(r.error.isEmpty());
    REQUIRE(r.imported == 8);
    // Nothing is left out silently: the fixture only uses types the reader maps.
    REQUIRE(r.skipped == 0);
    REQUIRE(r.skippedTypes.isEmpty());
    REQUIRE(r.typeCounts.value(QStringLiteral("LINE")) == 3);
    REQUIRE(r.typeCounts.value(QStringLiteral("CIRCLE")) == 1);
    REQUIRE(r.typeCounts.value(QStringLiteral("ARC")) == 1);
    REQUIRE(r.typeCounts.value(QStringLiteral("LWPOLYLINE")) == 1);
    REQUIRE(r.typeCounts.value(QStringLiteral("TEXT")) == 2);

    REQUIRE(r.document != nullptr);
    REQUIRE(r.document->layers().size() == 3);
    REQUIRE(r.document->layerByName(QStringLiteral("MUR")) != nullptr);
    REQUIRE(r.document->layerByName(QStringLiteral("COTE")) != nullptr);
    REQUIRE(r.document->entityCount() == 8);

    // Geometry in millimetres, corners as written in the DXF.
    const BBox2d box = r.document->extents();
    REQUIRE(box.min.x == Approx(0.0).margin(1e-9));
    REQUIRE(box.min.y == Approx(-65.0).margin(1.0)); // text descends below 0
    REQUIRE(box.max.x == Approx(1000.0).margin(1e-6));
    REQUIRE(box.max.y == Approx(538.0).margin(1.0));
}

TEST_CASE("the DWG dispatch goes through the native reader", "[dwg][native]")
{
    const QString path = goldenDwg("native-mini.dwg");
    REQUIRE(QFile::exists(path));
    const DxfImportResult r = importDwg(path);
    REQUIRE(r.ok);
    REQUIRE(r.imported == 8);
    // The native path publishes per-type counts and says so in its detail; the
    // libdxfrw path publishes none of the two.
    REQUIRE(!r.typeCounts.isEmpty());
    REQUIRE(r.detail.contains(QStringLiteral("native R2000 reader")));
    // The EED/alignment self-check must not have cost a single object.
    REQUIRE(r.detail.contains(QStringLiteral("could not be decoded")) == false);
}

TEST_CASE("native R2004-container reader reads a real AC1027 plan", "[dwg][native][ref]")
{
    const QString path = dwgRefFile(QStringLiteral("info_index_carto_1000-1.dwg"));
    if (!QFile::exists(path))
        SKIP("real DWG reference folder not present on this machine");

    REQUIRE(dwgNativeVersion(path) == QLatin1String("AC1027"));
    REQUIRE(dwgNativeHandles(path));

    const DwgNativeResult r = importDwgNative(path);
    REQUIRE(r.ok);
    // Measured: 1 792 entities (896 LWPOLYLINE + 896 TEXT), 64 layers, no
    // skipped object. LibreDWG 0.15 writes 1 793 DXF entities for the same
    // file (it splits one object the reader places whole).
    REQUIRE(r.imported == 1792);
    REQUIRE(r.skipped == 0);
    REQUIRE(r.typeCounts.value(QStringLiteral("LWPOLYLINE")) == 896);
    REQUIRE(r.typeCounts.value(QStringLiteral("TEXT")) == 896);
    REQUIRE(r.document != nullptr);
    REQUIRE(r.document->entityCount() == 1792);
    REQUIRE(r.document->layers().size() == 64);
    REQUIRE(r.document->layerByName(QStringLiteral("Level 60")) != nullptr);
    REQUIRE(r.document->layerByName(QStringLiteral("Level 61")) != nullptr);
    // The container is named in the detail, and the handle map is reported.
    REQUIRE(r.detail.contains(QStringLiteral("R2004 container")));
    REQUIRE(r.detail.contains(QStringLiteral("AcDb:Handles")));

    // The dispatch must take the native path, not the converter chain.
    const DxfImportResult d = importDwg(path);
    REQUIRE(d.ok);
    REQUIRE(d.imported == 1792);
    REQUIRE_FALSE(d.skippedTypes.contains(QStringLiteral("via-dwg2dxf")));
}

TEST_CASE("a DWG generation the reader does not cover is refused by name",
          "[dwg][native]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    // palier P2 covers the sectioned container with the 2010+ object header
    // (AC1024/AC1027/AC1032) and palier P1 the R2000 object layout. R2004
    // (AC1018) and R2007 (AC1021-AC1023) share the container but not the
    // object header, and have no test file here: they must be refused by name
    // so the caller falls through to the chain instead of reading them on a
    // guess (docs/DWG_NATIF.md §5).
    const QString r2004 = dir.filePath(QStringLiteral("fake2004.dwg"));
    QFile f(r2004);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("AC1018");
    f.write(QByteArray(600, '\0'));
    f.close();

    REQUIRE(dwgNativeVersion(r2004) == QLatin1String("AC1018"));
    REQUIRE_FALSE(dwgNativeHandles(r2004));
    const DwgNativeResult a = importDwgNative(r2004);
    REQUIRE_FALSE(a.ok);
    REQUIRE(a.unsupported);
    REQUIRE(a.error.contains(QStringLiteral("AC1018")));
    REQUIRE(a.document == nullptr);

    // A 2010+ signature over a file that is not a sectioned container: the
    // reader states its own refusal (named), it does not pretend to read.
    const QString fake2013 = dir.filePath(QStringLiteral("fake2013.dwg"));
    QFile g(fake2013);
    REQUIRE(g.open(QIODevice::WriteOnly));
    g.write("AC1027");
    g.write(QByteArray(600, '\0'));
    g.close();
    REQUIRE(dwgNativeHandles(fake2013));
    const DwgNativeResult b = importDwgNative(fake2013);
    REQUIRE_FALSE(b.ok);
    REQUIRE(b.document == nullptr);
    REQUIRE(b.error.contains(QStringLiteral("AC1027")));
    REQUIRE(b.error.contains(QStringLiteral("AcFssFcAJMB")));

    // A short/plain file is not mistaken for a DWG at all.
    const QString junk = dir.filePath(QStringLiteral("junk.dwg"));
    QFile h(junk);
    REQUIRE(h.open(QIODevice::WriteOnly));
    h.write("not a drawing");
    h.close();
    REQUIRE(dwgNativeVersion(junk).isEmpty());
    REQUIRE_FALSE(dwgNativeHandles(junk));
}

TEST_CASE("a truncated R2000 file is refused in bounded time", "[dwg][native]")
{
    // The object map of the fixture cut short: the reader must refuse (or
    // decode what survives) without wandering, and the dispatch must not crash.
    const QString path = goldenDwg("native-mini.dwg");
    QFile src(path);
    REQUIRE(src.open(QIODevice::ReadOnly));
    const QByteArray bytes = src.readAll();
    src.close();

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString cut = dir.filePath(QStringLiteral("cut.dwg"));
    QFile out(cut);
    REQUIRE(out.open(QIODevice::WriteOnly));
    out.write(bytes.left(bytes.size() / 3));
    out.close();

    REQUIRE(dwgNativeHandles(cut));
    const DwgNativeResult r = importDwgNative(cut);
    if (r.ok) {
        // Whatever survived is named: the per-type map must still add up to the
        // number of placed entities.
        int sum = 0;
        for (auto it = r.typeCounts.constBegin(); it != r.typeCounts.constEnd();
             ++it)
            sum += it.value();
        REQUIRE(sum == r.imported);
    } else {
        REQUIRE_FALSE(r.error.isEmpty());
    }
}

TEST_CASE("native R2000 reader decodes HATCH and ATTDEF behind a multi-block EED",
          "[dwg][native]")
{
    // Fixture: tests/golden/dwg/native-eed.dwg (5,4 Ko, AC1015), written by GNU
    // LibreDWG 0.15's dxf2dwg from native-eed.dxf, kept beside it. It carries
    // the two records the C1 reader lost (DWG-C1b):
    //   - a HATCH whose EED holds *two* blocks (3 and 12 bytes), a boundary of
    //     lines plus one arc, and an ANSI31 pattern scaled 25;
    //   - an ATTDEF with a default value ("A-01") and a prompt.
    // C1 answered imported 0 / skipped 2 with HATCH_UNDECODED and
    // ATTDEF_UNDECODED on this very file: the EED skip stopped after the first
    // block with a byte-aligned payload, and the ATTDEF decoder skipped its
    // default-value string, so neither record closed on its handle stream.
    const QString path = goldenDwg("native-eed.dwg");
    REQUIRE(QFile::exists(path));
    REQUIRE(dwgNativeVersion(path) == QLatin1String("AC1015"));

    const DwgNativeResult r = importDwgNative(path);
    REQUIRE(r.ok);
    REQUIRE(r.error.isEmpty());
    REQUIRE(r.imported == 2);
    REQUIRE(r.skipped == 0);
    REQUIRE(r.skippedTypes.isEmpty());
    REQUIRE(r.typeCounts.value(QStringLiteral("HATCH")) == 1);
    REQUIRE(r.typeCounts.value(QStringLiteral("ATTDEF")) == 1);
    REQUIRE(r.document != nullptr);
    REQUIRE(r.document->entityCount() == 2);

    // Neither record fell back to layer 0: a data start inside the EED also
    // cost the layer of both entities.
    REQUIRE(r.document->layerByName(QStringLiteral("HACHURE")) != nullptr);
    REQUIRE(r.document->layerByName(QStringLiteral("CART")) != nullptr);

    const HatchEntity* hatch = nullptr;
    const AttDefEntity* attdef = nullptr;
    for (const EntityId id : r.document->drawOrder()) {
        const Entity* e = r.document->entity(id);
        if (const auto* h = dynamic_cast<const HatchEntity*>(e))
            hatch = h;
        else if (const auto* a = dynamic_cast<const AttDefEntity*>(e))
            attdef = a;
    }
    REQUIRE(hatch != nullptr);
    REQUIRE(attdef != nullptr);
    REQUIRE(hatch->pattern == QLatin1String("ANSI31"));
    REQUIRE(hatch->scale == Approx(25.0).margin(1e-9));
    REQUIRE(hatch->rings.size() == 1);
    // 4 lines + the arc's own polyline: the arc must have been walked, not
    // dropped, so the ring is far longer than the 5 boundary edges.
    REQUIRE(hatch->rings[0].size() > 10);
    const BBox2d hb = hatch->bounds();
    REQUIRE(hb.min.x == Approx(0.0).margin(1e-6));
    REQUIRE(hb.max.x == Approx(5000.0).margin(1.0)); // the arc reaches x = 5000
    REQUIRE(hb.max.y == Approx(2000.0).margin(1e-6));

    REQUIRE(attdef->tag() == QLatin1String("REPERE"));
    REQUIRE(attdef->defaultValue() == QLatin1String("A-01"));
    REQUIRE(attdef->height() == Approx(120.0).margin(1e-9));
    REQUIRE(attdef->position().x == Approx(2000.0).margin(1e-9));
}
