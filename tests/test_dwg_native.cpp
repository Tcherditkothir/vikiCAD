#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>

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

TEST_CASE("a non-R2000 DWG is refused by name, not half-read",
          "[dwg][native]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    // A file that carries a DWG signature the reader does not cover (AC1027 =
    // R2013): importDwgNative must say so and leave the document alone, so the
    // caller can fall through to the historic chain.
    const QString path = dir.filePath(QStringLiteral("fake2013.dwg"));
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write("AC1027");
    f.write(QByteArray(64, '\0'));
    f.close();

    REQUIRE(dwgNativeVersion(path) == QLatin1String("AC1027"));
    REQUIRE_FALSE(dwgNativeHandles(path));
    const DwgNativeResult r = importDwgNative(path);
    REQUIRE_FALSE(r.ok);
    REQUIRE(r.unsupported);
    REQUIRE(r.error.contains(QStringLiteral("AC1015")));
    REQUIRE(r.document == nullptr);

    // A short/plain file is not mistaken for a DWG at all.
    const QString junk = dir.filePath(QStringLiteral("junk.dwg"));
    QFile g(junk);
    REQUIRE(g.open(QIODevice::WriteOnly));
    g.write("not a drawing");
    g.close();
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
