#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/DwgNativeReader.h"
#include "io/DwgRoute.h"
#include "io/DxfImporter.h"

using namespace viki;
using Catch::Approx;

namespace {

// Minimal hand-written R12-style ASCII DXF containing a layer, a line,
// a circle, an arc and an LWPOLYLINE (2000-style section for the latter).
const char* kFixture = R"(0
SECTION
2
HEADER
9
$INSUNITS
70
4
0
ENDSEC
0
SECTION
2
TABLES
0
TABLE
2
LAYER
70
1
0
LAYER
2
walls
70
0
62
1
6
CONTINUOUS
0
ENDTAB
0
ENDSEC
0
SECTION
2
ENTITIES
0
LINE
8
walls
10
0.0
20
0.0
11
100.0
21
50.0
0
CIRCLE
8
0
10
10.0
20
20.0
40
5.0
0
ARC
8
0
10
0.0
20
0.0
40
10.0
50
0.0
51
90.0
0
LWPOLYLINE
8
walls
90
3
70
1
10
0.0
20
0.0
10
50.0
20
0.0
42
1.0
10
50.0
20
50.0
0
ENDSEC
0
EOF
)";

} // namespace

TEST_CASE("DXF import: layers, entities, colors, arc angles", "[dxf]")
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("fixture.dxf"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(kFixture);
    }

    const DxfImportResult r = importDxf(path);
    REQUIRE(r.ok);
    REQUIRE(r.imported == 4);
    REQUIRE(r.document);

    Document& doc = *r.document;
    REQUIRE(doc.entityCount() == 4);

    // Layer "walls" exists, ACI 1 = red.
    Layer* walls = doc.layerByName(QStringLiteral("walls"));
    REQUIRE(walls);
    REQUIRE(walls->rgb == 0xFF0000);

    // Line on walls layer.
    const auto* line = dynamic_cast<const LineEntity*>(doc.entity(doc.drawOrder()[0]));
    REQUIRE(line);
    REQUIRE(line->layerId() == walls->id);
    REQUIRE(line->p2().x == Approx(100.0));

    const auto* circle = dynamic_cast<const CircleEntity*>(doc.entity(doc.drawOrder()[1]));
    REQUIRE(circle);
    REQUIRE(circle->radius() == Approx(5.0));

    // DXF arc 0..90 degrees CCW.
    const auto* arc = dynamic_cast<const ArcEntity*>(doc.entity(doc.drawOrder()[2]));
    REQUIRE(arc);
    REQUIRE(arc->sweep() == Approx(M_PI_2).margin(1e-6));

    // Closed LWPOLYLINE with a bulge on the second vertex.
    const auto* pl = dynamic_cast<const PolylineEntity*>(doc.entity(doc.drawOrder()[3]));
    REQUIRE(pl);
    REQUIRE(pl->isClosed());
    REQUIRE(pl->vertices().size() == 3);
    REQUIRE(pl->vertices()[1].bulge == Approx(1.0));
}

TEST_CASE("DXF import: missing file fails cleanly", "[dxf]")
{
    const DxfImportResult r = importDxf(QStringLiteral("/nonexistent/nope.dxf"));
    REQUIRE_FALSE(r.ok);
    REQUIRE_FALSE(r.error.isEmpty());
}

TEST_CASE("MTEXT inline formatting decodes to plain text", "[dxf][mtext]")
{
    using namespace viki;
    CHECK(decodeMtextContent(QStringLiteral("ABC\\PDEF")) ==
          QStringLiteral("ABC\nDEF"));
    CHECK(decodeMtextContent(
              QStringLiteral("{\\fArial|b0|i0|c0|p34;Hello} World")) ==
          QStringLiteral("Hello World"));
    CHECK(decodeMtextContent(QStringLiteral("\\H2.5x;Big\\~text")) ==
          QStringLiteral("Big text"));
    CHECK(decodeMtextContent(QStringLiteral("\\S1^2;")) == QStringLiteral("1/2"));
    CHECK(decodeMtextContent(QStringLiteral("\\\\lit \\{b\\}")) ==
          QStringLiteral("\\lit {b}"));
    CHECK(decodeMtextContent(QStringLiteral("\\A1;\\C3;red middle")) ==
          QStringLiteral("red middle"));
    CHECK(decodeMtextContent(QStringLiteral("\\U+00E9t\\U+00E9")) ==
          QStringLiteral("été"));
    CHECK(decodeTextSymbols(QStringLiteral("50%%d %%c10 %%p0.1 100%%%")) ==
          QStringLiteral("50° Ø10 ±0.1 100%"));
}

namespace {

const char* kTextFixture = R"(0
SECTION
2
ENTITIES
0
MTEXT
8
0
10
100.0
20
50.0
40
2.5
71
5
44
1.2
1
{\fArial|b0;Hello \H3.2x;world}\Pline 2
0
TEXT
8
0
10
0.0
20
0.0
40
3.5
1
50%%d and %%c10
50
0.0
72
1
11
30.0
21
40.0
73
3
0
ENDSEC
0

TEST_CASE("MTEXT inline formatting decodes to plain text", "[dxf][mtext]")
{
    using namespace viki;
    CHECK(decodeMtextContent(QStringLiteral("ABC\\PDEF")) ==
          QStringLiteral("ABC\nDEF"));
    CHECK(decodeMtextContent(
              QStringLiteral("{\\fArial|b0|i0|c0|p34;Hello} World")) ==
          QStringLiteral("Hello World"));
    CHECK(decodeMtextContent(QStringLiteral("\\H2.5x;Big\\~text")) ==
          QStringLiteral("Big text"));
    CHECK(decodeMtextContent(QStringLiteral("\\S1^2;")) == QStringLiteral("1/2"));
    CHECK(decodeMtextContent(QStringLiteral("\\\\lit \\{b\\}")) ==
          QStringLiteral("\\lit {b}"));
    CHECK(decodeMtextContent(QStringLiteral("\\A1;\\C3;red middle")) ==
          QStringLiteral("red middle"));
    CHECK(decodeMtextContent(QStringLiteral("\\U+00E9t\\U+00E9")) ==
          QStringLiteral("été"));
    CHECK(decodeTextSymbols(QStringLiteral("50%%d %%c10 %%p0.1 100%%%")) ==
          QStringLiteral("50° Ø10 ±0.1 100%"));
}

namespace {

const char* kTextFixture = R"(0
SECTION
2
ENTITIES
0
MTEXT
8
0
10
100.0
20
50.0
40
2.5
71
5
44
1.2
1
{\fArial|b0;Hello \H3.2x;world}\Pline 2
0
TEXT
8
0
10
0.0
20
0.0
40
3.5
1
50%%d and %%c10
50
0.0
72
1
11
30.0
21
40.0
73
3
0
ENDSEC
0
EOF
)";

} // namespace

TEST_CASE("DXF import: text justification and MTEXT attachment", "[dxf][mtext]")
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("text.dxf"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(kTextFixture);
    }

    const DxfImportResult r = importDxf(path);
    REQUIRE(r.ok);
    REQUIRE(r.imported == 2);
    Document& doc = *r.document;

    const auto* mt =
        dynamic_cast<const TextEntity*>(doc.entity(doc.drawOrder()[0]));
    REQUIRE(mt);
    CHECK(mt->text() == QStringLiteral("Hello world\nline 2"));
    CHECK(mt->position().x == Approx(100.0));
    CHECK(mt->height() == Approx(2.5));
    CHECK(mt->hAlign == TextHAlign::Center);   // attachment 5 = MiddleCenter
    CHECK(mt->vAlign == TextVAlign::Middle);
    CHECK(mt->lineSpacing == Approx(2.0));     // 1.2 * 5/3

    const auto* tx =
        dynamic_cast<const TextEntity*>(doc.entity(doc.drawOrder()[1]));
    REQUIRE(tx);
    CHECK(tx->text() == QStringLiteral("50° and Ø10"));
    // Justified TEXT anchors at the alignment point (code 11).
    CHECK(tx->position().x == Approx(30.0));
    CHECK(tx->position().y == Approx(40.0));
    CHECK(tx->hAlign == TextHAlign::Center);
    CHECK(tx->vAlign == TextVAlign::Top);
}

TEST_CASE("DXF reader rejoins dwg2dxf raw-newline value spills", "[dxf][mtext][reader]")
{
    // Reproduce exactly what LibreDWG's dwg2dxf does: it wraps a long MTEXT
    // value at 254 bytes by inserting a raw CR/LF *mid-value*; the spill-over
    // physical line then carries no group code. The reader must rejoin it
    // byte-for-byte (dropping the inserted newline), not drop it.
    QByteArray dxf;
    auto add = [&](const QByteArray& s) { dxf += s; dxf += "\r\n"; };
    add("0"); add("SECTION");
    add("2"); add("ENTITIES");
    add("0"); add("MTEXT");
    add("8"); add("0");
    add("10"); add("0.0");
    add("20"); add("0.0");
    add("40"); add("2.5");
    add("1");
    // 254-byte first segment, then a raw-newline spill (no code) ending in an
    // accented char + more text — the "protégé" truncation shape.
    QByteArray seg(254, 'A');
    dxf += seg;
    dxf += "\r\n";                       // the wrap dwg2dxf injects mid-value
    dxf += QByteArray::fromStdString("prot\xc3\xa9g\xc3\xa9 tail"); // "protégé tail"
    dxf += "\r\n";
    add("7"); add("Standard");           // next real group code resumes parsing
    add("0"); add("ENDSEC");
    add("0"); add("EOF");

    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("spill.dxf"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(dxf);
    }

    const DxfImportResult r = importDxf(path);
    REQUIRE(r.ok);
    REQUIRE(r.imported == 1);
    const auto* t =
        dynamic_cast<const TextEntity*>(r.document->entity(r.document->drawOrder()[0]));
    REQUIRE(t);
    // The value is the two physical lines joined with no separator.
    const QString expected =
        QString(254, QLatin1Char('A')) + QStringLiteral("protégé tail");
    CHECK(t->text() == expected);
    CHECK(t->text().endsWith(QStringLiteral("protégé tail")));
}

TEST_CASE("DXF reader leaves normal short values untouched", "[dxf][reader]")
{
    // A value shorter than the wrap width must never absorb the following
    // group-code line — guards against regressions on well-formed DXF.
    QByteArray dxf;
    auto add = [&](const QByteArray& s) { dxf += s; dxf += "\r\n"; };
    add("0"); add("SECTION");
    add("2"); add("ENTITIES");
    add("0"); add("TEXT");
    add("8"); add("0");
    add("10"); add("1.0");
    add("20"); add("2.0");
    add("40"); add("3.5");
    add("1"); add("short");
    add("0"); add("ENDSEC");
    add("0"); add("EOF");

    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("short.dxf"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(dxf);
    }
    const DxfImportResult r = importDxf(path);
    REQUIRE(r.ok);
    REQUIRE(r.imported == 1);
    const auto* t =
        dynamic_cast<const TextEntity*>(r.document->entity(r.document->drawOrder()[0]));
    REQUIRE(t);
    CHECK(t->text() == QStringLiteral("short"));
    CHECK(t->position().x == Approx(1.0));
    CHECK(t->position().y == Approx(2.0));
    CHECK(t->height() == Approx(3.5));
}

TEST_CASE("DXF import: ellipse with negative extrusion sweeps the correct half",
          "[dxf][ellipse]")
{
    // Half ellipse, params [pi, 2pi], horizontal major, extrusion (0,0,-1).
    // The OCS minor axis points -Y, so the correct WCS arc is the TOP half
    // (y > center). Without the extrusion fix we'd draw the bottom half.
    QByteArray dxf;
    auto add = [&](const QByteArray& s) { dxf += s; dxf += "\r\n"; };
    add("0"); add("SECTION");
    add("2"); add("ENTITIES");
    add("0"); add("ELLIPSE");
    add("8"); add("0");
    add("10"); add("0.0");
    add("20"); add("0.0");
    add("11"); add("10.0");
    add("21"); add("0.0");
    add("40"); add("0.5");
    add("41"); add("3.141592653589793");
    add("42"); add("6.283185307179586");
    add("210"); add("0.0");
    add("220"); add("0.0");
    add("230"); add("-1.0");
    add("0"); add("ENDSEC");
    add("0"); add("EOF");

    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("ell.dxf"));
    { QFile f(path); REQUIRE(f.open(QIODevice::WriteOnly)); f.write(dxf); }

    const DxfImportResult r = importDxf(path);
    REQUIRE(r.ok);
    REQUIRE(r.imported == 1);
    const auto* e =
        dynamic_cast<const EllipseEntity*>(r.document->entity(r.document->drawOrder()[0]));
    REQUIRE(e);
    const double mid = 0.5 * (e->startParam() + e->endParam());
    CHECK(e->pointAt(mid).y > 0.0); // top half
}

namespace {

// The real reference set: Lex's "Fond de plan MTL" folder holds the DWGs the
// 2026-12-07 report is about (a 75 Mo plan LibreDWG refuses, a 10 Mo plan that
// is fine, a 520 Mo one that is damaged). Another machine does not have it, so
// the cases below SKIP there — the same rule as the Gerber and PCB kits.
QString dwgRefFolder()
{
    return QStringLiteral(
        "/mnt/ssd120/ConceptsVariables/Concepts Variables/11-TPlants/DATA/"
        "exemples/Autocad_donnees/base de donnee");
}

bool haveDwgRefs()
{
    return QDir(dwgRefFolder()).exists();
}

} // namespace

TEST_CASE("DWG import: the count guard does not refuse a 2013 plan", "[dxf][dwg][ref]")
{
    if (!haveDwgRefs())
        SKIP("real DWG reference folder not present on this machine");

    // The regression this case exists for: a first version of the corrupt-count
    // guard (drw_reserve.h `plausibleCount`) assumed 8 raw bytes per vertex and
    // refused this whole healthy plan (68 671 entities, AC1027) — DWG 2010+
    // stores coordinates bit-packed, so that assumption is false. A guard that
    // closes a hang by refusing a good drawing is not a fix.
    const DxfImportResult r = importDwg(
        QDir(dwgRefFolder()).filePath(QStringLiteral("Fond de plan MTL/papineau -marie-anne.dwg")));
    REQUIRE(r.ok);
    CHECK(r.imported == 68671);
}

TEST_CASE("DWG import: a 2013 plan is read, within a bounded time", "[dxf][dwg][ref]")
{
    if (!haveDwgRefs())
        SKIP("real DWG reference folder not present on this machine");

    // Measured 2026-12-07: 5 760 entities, 2,8 s, 76 Mo RSS. The bound is wide
    // on purpose (a loaded machine must not fail the case) but a parse that
    // never returns now fails here instead of eating the machine.
    // Palier P2 (native R2004-container reader) reads the same file without a
    // converter: 5 738 entities, the 30 others are named and counted (19
    // HATCH_UNDECODED — cards DWG-C1b and t_5b790a79 —, 9 DIMENSION_ALIGNED,
    // 2 VIEWPORT); type by type LINE 2 972, LWPOLYLINE 1 571, ARC 30, CIRCLE 2,
    // SPLINE 323, TEXT 113, MTEXT 29 are exactly the DXF chain's counts.
    // DWG-C3 (2026-12-08) reads the table records — common object prefix,
    // is_xref_resolved, num_owned — which named every block header: the 10
    // INSERT_WITHOUT_BLOCK of the P2 reading became 10 placed inserts (5 728 →
    // 5 738) and the model-space header is found again.
    QElapsedTimer timer;
    timer.start();
    const DxfImportResult r = importDwg(
        QDir(dwgRefFolder()).filePath(QStringLiteral("TEMPLATES/A-30 ET RTE 116.dwg")));
    const qint64 ms = timer.elapsed();

    REQUIRE(r.ok);
    CHECK(r.imported == 5738);
    CHECK(ms < 30000);
    // No insert lost to an unnamed block any more.
    CHECK_FALSE(r.skippedTypes.contains(QStringLiteral("INSERT_WITHOUT_BLOCK")));
    // Every object of the map is accounted for: placed + named + block-owned +
    // without geometry + table records + merged == objectsInMap. This is the
    // invariant that makes "no silent loss" measurable, and it is exact.
    const QJsonObject rep = r.importReport;
    REQUIRE_FALSE(rep.isEmpty());
    CHECK(rep.value(QStringLiteral("objectsInMap")).toInteger() ==
          rep.value(QStringLiteral("placed")).toInteger() +
              rep.value(QStringLiteral("unknownTotal")).toInteger() +
              rep.value(QStringLiteral("blockOwnedEntities")).toInteger() +
              // Block content is placed in a BlockDef, not in the document:
              // it is accounted for separately from `placed` (décision de Lex,
              // 2026-12-12, option B).
              rep.value(QStringLiteral("blockEntitiesInstantiated")).toInteger() +
              rep.value(QStringLiteral("objectsWithoutGeometry")).toInteger() +
              rep.value(QStringLiteral("tableRecords")).toInteger() +
              rep.value(QStringLiteral("mergedObjects")).toInteger());
}

TEST_CASE("DWG import: the plan that used to kill both readers is read natively",
          "[dxf][dwg][ref]")
{
    if (!haveDwgRefs())
        SKIP("real DWG reference folder not present on this machine");

    // `TEMPLATE COMPLET YVES REV.6.dwg` (10,5 Mo, AC1027) used to be the worst
    // case of both chains: libdxfrw looped (>120 s, 100 % CPU) and LibreDWG
    // 0.13.3 wrote a truncated DXF, while the converter chain cost 11 Go of RSS
    // before being killed (docs/DEVLOG.md, 2026-12-07). Palier P2 reads it in
    // the tree: 14 396 entities in 0,4 s / 70 Mo, and the objects it leaves out
    // are named. The case keeps the bounded-time contract and now also pins
    // that the native path — not the chain — answers.
    const QString path =
        QDir(dwgRefFolder())
            .filePath(QStringLiteral("Fond de plan MTL/FICHIER INSTALLATION CAD/"
                                     "TEMPLATE COMPLET YVES REV.6.dwg"));
    QElapsedTimer timer;
    timer.start();
    const DxfImportResult r = importDwg(path);
    const qint64 ms = timer.elapsed();

    REQUIRE(r.ok);
    // DWG-C3: 15 295 (P2 read 14 881). The table records now decode, so blocks
    // are named and their inserts resolve; the 887 objects still named are the
    // types this reader does not map yet (DIMENSION, LEADER, HATCH, REGION,
    // SOLID, VIEWPORT) and every one of them carries its population.
    CHECK(r.imported == 15295);
    CHECK(ms < 30000);
    const QJsonObject rep = r.importReport;
    REQUIRE_FALSE(rep.isEmpty());
    CHECK(rep.value(QStringLiteral("objectsInMap")).toInteger() ==
          rep.value(QStringLiteral("placed")).toInteger() +
              rep.value(QStringLiteral("unknownTotal")).toInteger() +
              rep.value(QStringLiteral("blockOwnedEntities")).toInteger() +
              // Block content is placed in a BlockDef, not in the document:
              // it is accounted for separately from `placed` (décision de Lex,
              // 2026-12-12, option B).
              rep.value(QStringLiteral("blockEntitiesInstantiated")).toInteger() +
              rep.value(QStringLiteral("objectsWithoutGeometry")).toInteger() +
              rep.value(QStringLiteral("tableRecords")).toInteger() +
              rep.value(QStringLiteral("mergedObjects")).toInteger());
    // The native reader answered: no converter took part.
    CHECK_FALSE(r.skippedTypes.contains(QStringLiteral("via-dwg2dxf")));
    // And it says what it left out, with the population.
    CHECK(r.detail.contains(QStringLiteral("native R2004-container reader")));
    CHECK(r.detail.contains(QStringLiteral("types left out")));
    CHECK(r.detail.contains(QStringLiteral("block-owned entities counted")));
}

TEST_CASE("DWG refusal: the cause is one readable line out of the converter dump",
          "[dxf][dwg]")
{
    const QString dump = QStringLiteral(
        "Warning: checksum: 0xda8b16b2 (calculated) CRC mismatch 0x1f02c374\n"
        "ERROR: Invalid lit_length 4 > 3 bytes left\n"
        "ERROR: Failed to read R2004 Section Page Map.\n");
    CHECK(dwgCauseLine(dump) == QStringLiteral("Invalid lit_length 4 > 3 bytes left"));

    // No ERROR line: the first Warning is the best there is, prefix stripped.
    CHECK(dwgCauseLine(QStringLiteral("Warning: Invalid sections: 0 != numgaps: 7\n")) ==
          QStringLiteral("Invalid sections: 0 != numgaps: 7"));

    // Nothing usable at all is not a crash.
    CHECK(dwgCauseLine(QString()).isEmpty());

    // A wrapped log line stays one line, and a long one is capped.
    CHECK_FALSE(dwgCauseLine(QStringLiteral("ERROR: a\nb")).contains(QLatin1Char('\n')));
    const QString longCause = dwgCauseLine(QStringLiteral("ERROR: ") + QString(400, QLatin1Char('x')));
    CHECK(longCause.size() == 160);
    CHECK(longCause.endsWith(QStringLiteral("...")));
}

TEST_CASE("DWG refusal: the generation is read from the file signature", "[dxf][dwg]")
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("sig.dwg"));
    {
        QFile f(path);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("AC1027rest of the file");
    }
    CHECK(dwgFormatLabel(path) == QStringLiteral("AC1027 (2013)"));
    CHECK(dwgFormatLabel(dir.filePath(QStringLiteral("absent.dwg"))).isEmpty());

    // The remedy order is the project's decision (DWG-C4, 2026-12-08): with the
    // native reader first, a DXF re-export is the remedy that always works and
    // comes first; a newer LibreDWG is the second one, because it only widens
    // what the converter chain takes.
    const QString msg = dwgUnreadableMessage(QStringLiteral("AC1032 (2018)"),
                                             QStringLiteral("CRC mismatch"));
    CHECK(msg.contains(QStringLiteral("AC1032 (2018)")));
    CHECK(msg.contains(QStringLiteral("CRC mismatch")));
    CHECK(msg.indexOf(QStringLiteral("re-export")) <
          msg.indexOf(QStringLiteral("newer LibreDWG")));
    // The LibreDWG version stays readable: a refusal is re-judged after an
    // upgrade, so the message has to say which build refused.
    CHECK(msg.contains(QStringLiteral("LibreDWG ")));

    // A DXF of the same drawing next to the DWG is the first remedy already
    // done: the message names it instead of describing it.
    const QString sibling = dir.filePath(QStringLiteral("sig.dxf"));
    {
        QFile f(sibling);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("0\nEOF\n");
    }
    const QString withSibling = dwgUnreadableMessage(
        QStringLiteral("AC1032 (2018)"), QStringLiteral("CRC mismatch"), path);
    CHECK(withSibling.contains(sibling));
}

TEST_CASE("DWG route: one decision, read from the signature", "[dwg][route]")
{
    QTemporaryDir dir;
    auto routeOf = [&dir](const char* signature) {
        const QString path =
            dir.filePath(QStringLiteral("%1.dwg").arg(QString::fromLatin1(signature)));
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly))
            return DwgRoute{};
        f.write(signature);
        f.write(" rest of the file");
        f.close(); // QFile buffers: the route must read a CLOSED file
        return dwgRoute(path);
    };

    // The generations the in-tree reader decodes.
    for (const char* sig : {"AC1015", "AC1021", "AC1023", "AC1024", "AC1027",
                            "AC1032"}) {
        const DwgRoute r = routeOf(sig);
        INFO(sig);
        CHECK(r.isNative());
        CHECK(r.signature == QLatin1String(sig));
        CHECK_FALSE(r.generation.isEmpty());
        CHECK(dwgNativeHandles(
            dir.filePath(QStringLiteral("%1.dwg").arg(QString::fromLatin1(sig)))));
    }

    // AC1018 shares the container but not the object header: the converter
    // chain takes it, and the reason says why the native reader declines.
    const DwgRoute ac1018 = routeOf("AC1018");
    CHECK(ac1018.isConverter());
    CHECK(ac1018.reason.contains(QStringLiteral("AC1018")));
    CHECK(ac1018.label() == QStringLiteral("AC1018 (2004)"));

    // Older generations go down the chain too.
    CHECK(routeOf("AC1014").isConverter());
    CHECK(routeOf("AC1009").isConverter());

    // Not a DWG at all: refused with a remedy, and never routed to a reader.
    const QString notDwg = dir.filePath(QStringLiteral("not.dwg"));
    {
        QFile f(notDwg);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write("0\nSECTION\n");
    }
    const DwgRoute refused = dwgRoute(notDwg);
    CHECK_FALSE(refused.isNative());
    CHECK_FALSE(refused.isConverter());
    CHECK_FALSE(refused.remedy.isEmpty());
    CHECK(dwgReaderName(refused.reader) == QStringLiteral("refused"));
    CHECK(dwgFormatLabel(notDwg).isEmpty());

    // The JSON surface the CLI (`dwg-route`) and the plugin read.
    const QJsonObject json = dwgRouteJson(routeOf("AC1027"));
    CHECK(json.value(QStringLiteral("reader")).toString() ==
          QStringLiteral("native"));
    CHECK(json.value(QStringLiteral("label")).toString() ==
          QStringLiteral("AC1027 (2013)"));
    CHECK(json.value(QStringLiteral("native")).toBool());
    CHECK(dwgRouteLine(routeOf("AC1027"))
              .contains(QStringLiteral("native reader")));
}
