#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "io/DwgNativeReader.h"
#include "io/DxfImporter.h"
#include "io/NativeStore.h"
#include "io/QueryJson.h"
#include "render/Primitives.h"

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

// ---------------------------------------------------------------------------
// Palier P3 — R2007 (AC1021): Reed-Solomon pages, R2007 object header
// ---------------------------------------------------------------------------
TEST_CASE("native R2007 reader decodes a real AC1021 file", "[dwg][native]")
{
    // tests/golden/dwg/native-r2007.dwg: native-eed.dxf written as AC1021 by
    // GNU LibreDWG 0.15 (dxf2dwg --as r2007), so the fixture carries the two
    // records the R2000 fixture carries (a HATCH behind a multi-block EED and
    // an ATTDEF with a default value) through the Reed-Solomon container.
    const QString path = goldenDwg("native-r2007.dwg");
    REQUIRE(QFile::exists(path));
    REQUIRE(dwgNativeVersion(path) == QLatin1String("AC1021"));
    REQUIRE(dwgNativeHandles(path));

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

    // The container is named as read, and the Reed-Solomon counters published.
    REQUIRE(r.detail.contains(QStringLiteral("R2007 Reed-Solomon")));
    REQUIRE(r.detail.contains(
        QStringLiteral("0 bytes repaired by the Reed-Solomon parity")));

    // The report: which container, and an empty unknown list rather than a
    // silence.
    REQUIRE(r.report.value(QStringLiteral("format")).toString() ==
            QLatin1String("AC1021"));
    REQUIRE(r.report.value(QStringLiteral("container")).toString() ==
            QLatin1String("R2007 Reed-Solomon"));
    REQUIRE(r.report.value(QStringLiteral("unknownObjects")).toArray().isEmpty());
    REQUIRE(r.report.value(QStringLiteral("placed")).toInteger() == 2);

    // The dispatch takes the native path, not libdxfrw (which loses content on
    // an AC1021 file: docs/DWG_NATIF.md §2.7).
    const DxfImportResult d = importDwg(path);
    REQUIRE(d.ok);
    REQUIRE(d.imported == 2);
    REQUIRE_FALSE(d.skippedTypes.contains(QStringLiteral("via-dwg2dxf")));
    REQUIRE_FALSE(d.importReport.isEmpty());
}

TEST_CASE("the Reed-Solomon parity repairs a damaged R2007 page", "[dwg][native]")
{
    // One flipped byte inside a data page is one code-word error, and the
    // (255,251) parity is there to undo it: the import must yield exactly the
    // pristine reading, and say that it repaired a byte. Without the parity the
    // page would either fail or — worse — decode to plausible garbage.
    QFile src(goldenDwg("native-r2007.dwg"));
    REQUIRE(src.open(QIODevice::ReadOnly));
    QByteArray bytes = src.readAll();
    src.close();
    // 0x1400 lies inside the objects page (the page map puts it at 0x1380).
    bytes[0x1400] = char(quint8(bytes.at(0x1400)) ^ 0x5a);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString damaged = dir.filePath(QStringLiteral("damaged-r2007.dwg"));
    QFile out(damaged);
    REQUIRE(out.open(QIODevice::WriteOnly));
    out.write(bytes);
    out.close();

    const DwgNativeResult r = importDwgNative(damaged);
    REQUIRE(r.ok);
    REQUIRE(r.imported == 2);
    REQUIRE(r.skipped == 0);
    REQUIRE(r.document != nullptr);
    REQUIRE(r.document->entityCount() == 2);
    // The repair is reported, not silent.
    REQUIRE(r.detail.contains(QStringLiteral("Reed-Solomon")));
    REQUIRE(r.detail.contains(
        QStringLiteral("1 bytes repaired by the Reed-Solomon parity")));

    const DwgNativeResult pristine = importDwgNative(goldenDwg("native-r2007.dwg"));
    REQUIRE(pristine.ok);
    const QJsonObject a = queryjson::describeJson(*r.document);
    const QJsonObject b = queryjson::describeJson(*pristine.document);
    REQUIRE(a.value(QStringLiteral("entityCount")) ==
            b.value(QStringLiteral("entityCount")));
    REQUIRE(a.value(QStringLiteral("layers")) == b.value(QStringLiteral("layers")));
}

TEST_CASE("a truncated R2007 file is refused by name", "[dwg][native]")
{
    QFile src(goldenDwg("native-r2007.dwg"));
    REQUIRE(src.open(QIODevice::ReadOnly));
    const QByteArray bytes = src.readAll();
    src.close();

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString cut = dir.filePath(QStringLiteral("cut-r2007.dwg"));
    QFile out(cut);
    REQUIRE(out.open(QIODevice::WriteOnly));
    out.write(bytes.left(0x900)); // the file header, and nothing usable after it
    out.close();

    REQUIRE(dwgNativeVersion(cut) == QLatin1String("AC1021"));
    REQUIRE(dwgNativeHandles(cut));
    const DwgNativeResult r = importDwgNative(cut);
    REQUIRE_FALSE(r.ok);
    REQUIRE(r.document == nullptr);
    // The refusal names the generation and the page it could not read.
    REQUIRE(r.error.contains(QStringLiteral("AC1021")));
}

TEST_CASE("the import report answers unknownObjects after a save and a reload",
          "[dwg][native][describe]")
{
    // The card's proof: an object the reader left out must stay answerable from
    // the .vkd alone, as `unknownObjects` in `query --describe`, long after the
    // source DWG is gone. The report travels in the document's meta.
    const DwgNativeResult r = importDwgNative(goldenDwg("native-r2007.dwg"));
    REQUIRE(r.ok);
    REQUIRE(r.document != nullptr);

    QJsonObject report = r.report;
    QJsonArray unknown;
    unknown.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("DIMENSION")},
                               {QStringLiteral("count"), 3}});
    report[QStringLiteral("unknownObjects")] = unknown;
    report[QStringLiteral("unknownTotal")] = 3;
    r.document->setImportReport(report);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString vkd = dir.filePath(QStringLiteral("import.vkd"));
    QString error;
    REQUIRE(NativeStore::save(*r.document, vkd, error));

    const auto loaded = NativeStore::load(vkd, error);
    REQUIRE(loaded != nullptr);
    REQUIRE(loaded->hasImportReport());

    const QJsonObject d = queryjson::describeJson(*loaded);
    const QJsonArray left = d.value(QStringLiteral("unknownObjects")).toArray();
    REQUIRE(left.size() == 1);
    REQUIRE(left.at(0).toObject().value(QStringLiteral("type")).toString() ==
            QLatin1String("DIMENSION"));
    REQUIRE(left.at(0).toObject().value(QStringLiteral("count")).toInt() == 3);
    // The whole report is there too, so the container and the map size survive.
    REQUIRE(d.value(QStringLiteral("import"))
                .toObject()
                .value(QStringLiteral("container"))
                .toString() == QLatin1String("R2007 Reed-Solomon"));

    // A document that never came from an importer says nothing at all: no empty
    // `unknownObjects` key to mistake for "the importer looked and found none".
    Document native;
    REQUIRE_FALSE(queryjson::describeJson(native).contains(
        QStringLiteral("unknownObjects")));
}

// ---------------------------------------------------------------------------
// DWG-C4 — integration: the published account (version, reader, time), the
// memory ceiling that refuses instead of freezing, and the summary line every
// channel shows.
// ---------------------------------------------------------------------------

TEST_CASE("the DWG import publishes its generation, reader and wall time",
          "[dwg][native][c4]")
{
    const QString path = goldenDwg("native-mini.dwg");
    REQUIRE(QFile::exists(path));
    const DxfImportResult r = importDwg(path);
    REQUIRE(r.ok);
    // The route's answer travels with the result: a success names what read it.
    REQUIRE(r.reader == QLatin1String("native"));
    REQUIRE(r.dwgVersion == QLatin1String("AC1015 (2000)"));
    REQUIRE(r.elapsedMs >= 0);
    // The report carries the time too, so a corpus table is rebuilt from the
    // product and not from a `time` wrapper.
    REQUIRE(r.importReport.contains(QStringLiteral("elapsedMs")));
    REQUIRE(r.importReport.value(QStringLiteral("format")).toString() ==
            QLatin1String("AC1015"));
    REQUIRE(r.detail.contains(QStringLiteral("AC1015 (2000): native R2000 reader")));
    REQUIRE(r.detail.contains(QStringLiteral("read in ")));

    // ONE summary line for the CLI, the GUI and (through the CLI) the plugin.
    const QString summary = dxfImportSummary(r, path);
    INFO(summary.toStdString());
    REQUIRE(summary.contains(QStringLiteral("AC1015 (2000) read by the native reader")));
    REQUIRE(summary.contains(QStringLiteral("Imported 8 entities")));
    // A DWG success never carries the converter marker: the reader is named,
    // and the chain is not silently credited.
    REQUIRE_FALSE(summary.contains(QStringLiteral("via-dwg2dxf")));
}

TEST_CASE("the import summary never reports an empty drawing in silence",
          "[dwg][c4]")
{
    // A result with zero entities and zero named objects is either an empty
    // drawing or a reader that said nothing — the line says which.
    DxfImportResult empty;
    empty.ok = true;
    const QString msg = dxfImportSummary(empty, QStringLiteral("drawing.dwg"));
    INFO(msg.toStdString());
    REQUIRE(msg.contains(QStringLiteral("the drawing is empty")));

    // All objects named and none mapped is not a success sentence: it names the
    // types and says none was mapped.
    DxfImportResult named;
    named.ok = true;
    named.skipped = 53;
    named.skippedTypes = {QStringLiteral("HATCH"), QStringLiteral("REGION")};
    const QString namedMsg = dxfImportSummary(named, QStringLiteral("p.dwg"));
    INFO(namedMsg.toStdString());
    REQUIRE(namedMsg.contains(QStringLiteral("none mapped")));
    REQUIRE(namedMsg.contains(QStringLiteral("HATCH")));
}

TEST_CASE("a DWG past the reader's budget is refused by name, not frozen",
          "[dwg][native][c4]")
{
    // The ceiling is the one the reader applies before it reads a page
    // (docs/DWG_NATIF.md §5): VIKICAD_DWG_MAX_MB lets the suite drive it to
    // 1 Mo so the case costs nothing and needs no 2 Go file.
    struct CeilingGuard {
        ~CeilingGuard() { qunsetenv("VIKICAD_DWG_MAX_MB"); }
    } guard;
    qputenv("VIKICAD_DWG_MAX_MB", "1");

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("huge.dwg"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        // A real sectioned signature, then a sparse body past the ceiling: the
        // refusal must happen on the size alone, before any page is read.
        f.write("AC1027");
        REQUIRE(f.resize(3 * 1024 * 1024));
    }

    const DwgNativeResult native = importDwgNative(path);
    REQUIRE_FALSE(native.ok);
    REQUIRE(native.fatal);
    REQUIRE(native.imported == 0);
    REQUIRE(native.error.contains(QStringLiteral("budget of 1 Mo")));
    REQUIRE(native.detail.contains(QStringLiteral("VIKICAD_DWG_MAX_MB")));

    // The exact refusal sentence is part of the contract: a budget pinned by
    // the variable has no relation to the machine's RAM, so the 70 % phrase
    // must NOT appear. The path, the real MemAvailable, the size, the estimate
    // and the value to paste into the variable are all in the sentence.
    INFO(native.error.toStdString());
    INFO(native.detail.toStdString());
    REQUIRE(native.error.contains(path));
    REQUIRE(native.detail.contains(path));
    REQUIRE(native.error.contains(QStringLiteral("fixed by VIKICAD_DWG_MAX_MB")));
    REQUIRE_FALSE(native.error.contains(QStringLiteral("70 % of the machine's RAM")));
    REQUIRE_FALSE(native.detail.contains(QStringLiteral("70 % of the machine's RAM")));
    REQUIRE(native.error.contains(QStringLiteral("3.0 Mo")));
    REQUIRE(native.error.contains(QStringLiteral("budget of 1 Mo")));
    REQUIRE(native.error.contains(QStringLiteral("RAM free")));
    REQUIRE(native.detail.contains(QStringLiteral("MemAvailable:")));
    const QRegularExpression freeRe(QStringLiteral("MemAvailable: (\\d+\\.\\d+ Go|\\d+ Mo)"));
    const QRegularExpressionMatch freeMatch = freeRe.match(native.detail);
    REQUIRE(freeMatch.hasMatch());
    REQUIRE_FALSE(freeMatch.captured(1).isEmpty());
    // The value to paste: 3 Mo x 1.8 = 5.4 Mo -> rounded UP to 6 Mo.
    REQUIRE(native.error.contains(QStringLiteral("VIKICAD_DWG_MAX_MB=6 Mo")));

    // The CLI publishes the same sentence in `message`, not only in `detail`.
    const DxfImportResult r = importDwg(path);
    REQUIRE_FALSE(r.ok);
    REQUIRE(r.error.contains(QStringLiteral("budget of 1 Mo")));
    // The chain was NOT tried: no reader is named, and the detail is the
    // ceiling note, not a dwg2dxf dump.
    REQUIRE(r.reader.isEmpty());
    REQUIRE_FALSE(r.detail.contains(QStringLiteral("ERROR:")));
    REQUIRE_FALSE(r.skippedTypes.contains(QStringLiteral("via-dwg2dxf")));
}

TEST_CASE("the guard is a memory budget, not a file-size ceiling", "[dwg][native][c4]")
{
    // Décision de Lex, 2026-12-08: a fixed GiB cap blocked the very files the
    // native reader exists for. With a budget large enough, a file past the old
    // 1 GiB ceiling is *not* refused by the budget any more — it goes on to be
    // parsed (and fails here only because the body is sparse nonsense).
    struct BudgetGuard {
        ~BudgetGuard() { qunsetenv("VIKICAD_DWG_MAX_MB"); }
    } guard;
    qputenv("VIKICAD_DWG_MAX_MB", "16384"); // 16 GiB budget

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("big.dwg"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("AC1027");
        REQUIRE(f.resize(5LL * 1024 * 1024 * 1024)); // 5 GiB sparse, past 1 GiB
    }

    const DwgNativeResult native = importDwgNative(path);
    // Whatever happens next, it is NOT the budget sentence: 5 GiB x 1.8 = 9 GiB
    // fits a 16 GiB budget, as a 31 GiB workstation's default budget would.
    INFO(native.error.toStdString());
    REQUIRE_FALSE(native.error.contains(QStringLiteral("budget of")));
    REQUIRE_FALSE(native.detail.contains(QStringLiteral("VIKICAD_DWG_MAX_MB overrides")));

    // And with the default budget on this machine (70 % of RAM), a 4 GiB file is
    // admitted too: the ceiling that used to be 1 GiB no longer exists.
    qunsetenv("VIKICAD_DWG_MAX_MB");
    const QString four = dir.filePath(QStringLiteral("four.dwg"));
    {
        QFile f(four);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("AC1027");
        REQUIRE(f.resize(4LL * 1024 * 1024 * 1024));
    }
    const DwgNativeResult def = importDwgNative(four);
    INFO(def.error.toStdString());
    REQUIRE_FALSE(def.error.contains(QStringLiteral("budget of")));
}

TEST_CASE("the default-mode refusal says 70 % of RAM and names the real free RAM",
          "[dwg][native][c4]")
{
    // No VIKICAD_DWG_MAX_MB: the budget IS 70 % of MemTotal, so the phrase is
    // true and must be there. A 14 GiB sparse AC1027 file costs 25.2 GiB on the
    // measured model — past the ~22 GiB default budget on this workstation.
    struct BudgetGuard {
        ~BudgetGuard() { qunsetenv("VIKICAD_DWG_MAX_MB"); }
    } guard;
    qunsetenv("VIKICAD_DWG_MAX_MB");

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("default-huge.dwg"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("AC1027");
        REQUIRE(f.resize(14LL * 1024 * 1024 * 1024));
    }

    const DwgNativeResult native = importDwgNative(path);
    REQUIRE_FALSE(native.ok);
    REQUIRE(native.fatal);
    INFO(native.error.toStdString());
    INFO(native.detail.toStdString());
    REQUIRE(native.error.contains(path));
    REQUIRE(native.detail.contains(path));
    REQUIRE(native.error.contains(QStringLiteral("70 % of the machine's RAM")));
    REQUIRE(native.detail.contains(QStringLiteral("70 % of the machine's RAM")));
    REQUIRE_FALSE(native.error.contains(QStringLiteral("fixed by VIKICAD_DWG_MAX_MB")));
    REQUIRE(native.error.contains(QStringLiteral("14.0 Go")));
    REQUIRE(native.error.contains(QStringLiteral("25.2 Go")));
    REQUIRE(native.error.contains(QStringLiteral("RAM free")));
    REQUIRE(native.detail.contains(QStringLiteral("MemAvailable:")));
    REQUIRE(native.error.contains(QStringLiteral("VIKICAD_DWG_MAX_MB=")));
}

// Décision de Lex, 2026-12-12 (option B): a DWG draws the block definitions an
// INSERT references, up to 1 000 000 block-owned entities, and refuses by name
// beyond that. These cases pin the fix without naming the signalment file:
// the portable fixture carries one named block with two LINE and one INSERT.
TEST_CASE("native R2013 instantiates the block definitions an INSERT references",
          "[dwg][native][blocks]")
{
    const QString path = goldenDwg("native-blocks.dwg");
    REQUIRE(QFile::exists(path));
    const DwgNativeResult r = importDwgNative(path);
    REQUIRE(r.ok);
    REQUIRE(r.error.isEmpty());
    // Before the fix: 3 entities placed, 0 block entities, 4 counted and
    // skipped. After: the two LINE live in the definition, not in model space.
    REQUIRE(r.imported == 3);
    REQUIRE(r.document != nullptr);
    REQUIRE(r.document->entityCount() == 3);
    const BlockDef* def = r.document->blockByName(QStringLiteral("CADRAGE"));
    REQUIRE(def != nullptr);
    REQUIRE(def->entities.size() == 2);

    const QJsonObject rep = r.report;
    CHECK(rep.value(QStringLiteral("blockReferencedDefinitions")).toInt() == 1);
    // The budget counts the BLOCK/ENDBLK markers too (4 entities in the
    // referenced definition); only the two LINE are actually placed.
    CHECK(rep.value(QStringLiteral("blockEntitiesToInstantiate")).toInt() == 4);
    CHECK(rep.value(QStringLiteral("blockEntitiesInstantiated")).toInt() == 2);
    CHECK(rep.value(QStringLiteral("blockInstantiationCeiling")).toInt() ==
          1000000);
    CHECK(rep.value(QStringLiteral("blockOwnedEntities")).toInt() == 0);
    CHECK(r.detail.contains(QStringLiteral("block-owned entities instantiated")));

    // What the user actually sees: the INSERT emits the definition's lines,
    // not the 4x4 mm marker of a broken reference.
    const InsertEntity* ins = nullptr;
    for (const EntityId id : r.document->drawOrder()) {
        const Entity* e = r.document->entity(id);
        if (e && e->typeName() == QLatin1String("insert")) {
            ins = dynamic_cast<const InsertEntity*>(e);
            break;
        }
    }
    REQUIRE(ins != nullptr);
    CHECK(ins->blockName == QStringLiteral("CADRAGE"));
    RenderContext ctx;
    ctx.doc = r.document.get();
    PrimitiveList prims;
    ins->buildPrimitives(ctx, prims);
    CHECK(prims.strokes.size() == 2);
}

TEST_CASE("a drawing past the block ceiling is refused by name, never partly drawn",
          "[dwg][native][blocks]")
{
    struct EnvGuard {
        ~EnvGuard() { qunsetenv("VIKICAD_DWG_BLOCK_MAX"); }
    } guard;
    // The variable may only LOWER the arbitrated ceiling; on this fixture a
    // limit of 1 makes the two referenced block entities cross it.
    qputenv("VIKICAD_DWG_BLOCK_MAX", "1");
    const QString path = goldenDwg("native-blocks.dwg");

    const DwgNativeResult r = importDwgNative(path);
    REQUIRE_FALSE(r.ok);
    REQUIRE(r.fatal);
    REQUIRE(r.document == nullptr);
    INFO(r.error.toStdString());
    CHECK(r.error.contains(path));
    CHECK(r.error.contains(QStringLiteral("exceeds the block-instantiation ceiling")));
    CHECK(r.error.contains(QStringLiteral("2 entities")));
    CHECK(r.error.contains(QStringLiteral("limit of 1")));
    CHECK(r.error.contains(QStringLiteral("partial plan")));

    // FINAL: the public dispatch must not fall through to the lossy converter
    // chain and quietly show a different drawing instead of the refusal.
    const DxfImportResult d = importDwg(path);
    REQUIRE_FALSE(d.ok);
    REQUIRE(d.document == nullptr);
    CHECK(d.error.contains(QStringLiteral("block-instantiation ceiling")));
}

TEST_CASE("the real YVES plan instantiates its INSERT-referenced blocks",
          "[dwg][native][blocks][ref]")
{
    const QString path = dwgRefFile(QStringLiteral(
        "FICHIER INSTALLATION CAD/TEMPLATE COMPLET YVES REV.6.dwg"));
    if (!QFile::exists(path))
        SKIP("real DWG reference folder not present on this machine");
    REQUIRE(QFileInfo(path).size() == 10536104);

    const DwgNativeResult r = importDwgNative(path);
    REQUIRE(r.ok);
    REQUIRE(r.document != nullptr);
    // The top-level drawing is unchanged: block content is not counted as
    // document entities (the DXF builder follows the same rule).
    REQUIRE(r.imported == 15295);
    REQUIRE(r.document->entityCount() == 15295);

    const QJsonObject rep = r.report;
    CHECK(rep.value(QStringLiteral("blockReferencedDefinitions")).toInt() > 300);
    CHECK(rep.value(QStringLiteral("blockEntitiesToInstantiate")).toInt() > 10000);
    CHECK(rep.value(QStringLiteral("blockEntitiesInstantiated")).toInt() > 10000);
    CHECK(rep.value(QStringLiteral("blockInstantiationCeiling")).toInt() ==
          1000000);
    int filled = 0;
    for (const auto& b : r.document->blocks())
        if (!b->entities.empty())
            ++filled;
    CHECK(filled > 300);
    CHECK(r.detail.contains(QStringLiteral("block-owned entities instantiated")));
}
