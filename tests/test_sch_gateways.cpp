#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>

#include "doc/Document.h"
#include "io/KicadSchIo.h"
#include "sch/Netlist.h"
#include "sch/NetlistExport.h"
#include "sch/SchPlot.h"

// S4 — the gateways, proved against a file another tool wrote.
//
// The fixture below is a hand-written but REAL `.kicad_sch`: `kicad-cli 9.0.8
// sch export netlist` reads it and answers
//
//   VIN     -> R1-1        GND     -> R2-2
//   unnamed -> R1-2, R2-1
//
// so the expectations here are not "what our reader does", they are what KiCad
// itself says the sheet means. Two resistors in series: R1 pin 1 to a VIN
// label, R1 pin 2 wired to R2 pin 1, R2 pin 2 on a GND power port.
namespace {

const char* kTwoResistors = R"KICAD((kicad_sch (version 20231120) (generator "eeschema")
  (uuid "9e9b4c2a-0000-4000-8000-000000000001")
  (paper "A4")
  (lib_symbols
    (symbol "Device:R"
      (pin_numbers hide) (pin_names (offset 0)) (in_bom yes) (on_board yes)
      (property "Reference" "R" (at 2.032 0 90) (effects (font (size 1.27 1.27))))
      (property "Value" "R" (at 0 0 90) (effects (font (size 1.27 1.27))))
      (property "Footprint" "" (at -1.778 0 90) (effects (font (size 1.27 1.27)) hide))
      (symbol "R_0_1"
        (rectangle (start -1.016 -2.54) (end 1.016 2.54)
          (stroke (width 0.254) (type default)) (fill (type none)))
      )
      (symbol "R_1_1"
        (pin passive line (at 0 3.81 270) (length 1.27)
          (name "~" (effects (font (size 1.27 1.27))))
          (number "1" (effects (font (size 1.27 1.27)))))
        (pin passive line (at 0 -3.81 90) (length 1.27)
          (name "~" (effects (font (size 1.27 1.27))))
          (number "2" (effects (font (size 1.27 1.27)))))
      )
    )
  )
  (wire (pts (xy 100 88.62) (xy 100 92.38))
    (stroke (width 0) (type default)) (uuid "9e9b4c2a-0000-4000-8000-000000000002"))
  (wire (pts (xy 90 81) (xy 100 81))
    (stroke (width 0) (type default)) (uuid "9e9b4c2a-0000-4000-8000-000000000003"))
  (label "VIN" (at 90 81 0)
    (effects (font (size 1.27 1.27)) (justify left bottom))
    (uuid "9e9b4c2a-0000-4000-8000-000000000004"))
  (global_label "GND" (shape input) (at 100 100 0)
    (effects (font (size 1.27 1.27)) (justify left))
    (uuid "9e9b4c2a-0000-4000-8000-000000000005"))
  (symbol (lib_id "Device:R") (at 100 84.81 0) (unit 1)
    (in_bom yes) (on_board yes) (dnp no)
    (uuid "9e9b4c2a-0000-4000-8000-000000000006")
    (property "Reference" "R1" (at 102.032 84.81 0) (effects (font (size 1.27 1.27))))
    (property "Value" "10k" (at 100 84.81 0) (effects (font (size 1.27 1.27))))
    (property "Footprint" "Resistor_SMD:R_0805_2012Metric" (at 99 84.81 0)
      (effects (font (size 1.27 1.27)) hide))
    (pin "1" (uuid "9e9b4c2a-0000-4000-8000-000000000007"))
    (pin "2" (uuid "9e9b4c2a-0000-4000-8000-000000000008"))
    (instances (project "two_resistors"
      (path "/9e9b4c2a-0000-4000-8000-000000000001" (reference "R1") (unit 1))))
  )
  (symbol (lib_id "Device:R") (at 100 96.19 0) (unit 1)
    (in_bom yes) (on_board yes) (dnp no)
    (uuid "9e9b4c2a-0000-4000-8000-000000000009")
    (property "Reference" "R2" (at 102.032 96.19 0) (effects (font (size 1.27 1.27))))
    (property "Value" "1k" (at 100 96.19 0) (effects (font (size 1.27 1.27))))
    (property "Footprint" "Resistor_SMD:R_0805_2012Metric" (at 99 96.19 0)
      (effects (font (size 1.27 1.27)) hide))
    (pin "1" (uuid "9e9b4c2a-0000-4000-8000-00000000000a"))
    (pin "2" (uuid "9e9b4c2a-0000-4000-8000-00000000000b"))
    (instances (project "two_resistors"
      (path "/9e9b4c2a-0000-4000-8000-000000000001" (reference "R2") (unit 1))))
  )
  (sheet_instances (path "/" (page "1")))
)
)KICAD";

QString writeFixture(const QTemporaryDir& dir)
{
    const QString path = dir.filePath(QStringLiteral("two_resistors.kicad_sch"));
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    ts << QString::fromUtf8(kTwoResistors);
    ts.flush();
    f.close();
    return path;
}

QString readAll(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return QString();
    return QString::fromUtf8(f.readAll());
}

// The net a pin landed in, by name.
QString netOf(const viki::sch::Netlist& nl, const QString& ref, const QString& pin)
{
    for (const auto& net : nl.nets)
        for (const auto& p : net.pins)
            if (p.designator == ref && p.pin == pin)
                return net.name;
    return QString();
}

} // namespace

TEST_CASE("kicad_sch: a two-resistor sheet is read into entities", "[sch][s4]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = writeFixture(dir);

    REQUIRE(viki::looksLikeKicadSch(path));
    viki::KicadSchImportResult imp = viki::importKicadSch(path);
    REQUIRE(imp.ok);
    REQUIRE(imp.document != nullptr);
    CHECK(imp.symbols == 2);
    CHECK(imp.pins == 4);
    CHECK(imp.wires == 2);
    CHECK(imp.labels == 2);
    CHECK(imp.entities == 10); // 2 bodies + 4 pins + 2 wires + 2 labels
    CHECK(imp.document->drawOrder().size() == 10);
}

TEST_CASE("kicad_sch: the netlist agrees with what KiCad says the sheet means", "[sch][s4]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    viki::KicadSchImportResult imp = viki::importKicadSch(writeFixture(dir));
    REQUIRE(imp.ok);

    const viki::sch::Netlist nl = viki::sch::buildNetlist(*imp.document);
    CHECK(nl.stats.components == 2);
    CHECK(nl.stats.pins == 4);
    CHECK(nl.stats.nets == 3);
    CHECK(nl.orphans.empty());

    CHECK(netOf(nl, QStringLiteral("R1"), QStringLiteral("1")) == QStringLiteral("VIN"));
    CHECK(netOf(nl, QStringLiteral("R2"), QStringLiteral("2")) == QStringLiteral("GND"));
    // The two middle pins are one net, and it is the SAME net — a reader that
    // mis-flips the symbol's local Y joins R1-1 with R1-2 instead, which is why
    // this assertion is written with both designators and not just one.
    const QString middle = netOf(nl, QStringLiteral("R1"), QStringLiteral("2"));
    CHECK(middle == netOf(nl, QStringLiteral("R2"), QStringLiteral("1")));
    CHECK(middle != QStringLiteral("VIN"));
    CHECK(middle != QStringLiteral("GND"));

    // Values and footprints ride on the pins, as the Altium importer does.
    bool tenK = false;
    for (const auto& c : nl.components)
        if (c.designator == QStringLiteral("R1")) {
            tenK = c.value == QStringLiteral("10k")
                   && c.footprint == QStringLiteral("Resistor_SMD:R_0805_2012Metric");
        }
    CHECK(tenK);
}

TEST_CASE("netlist export: protel sections, one line per net", "[sch][s4]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    viki::KicadSchImportResult imp = viki::importKicadSch(writeFixture(dir));
    REQUIRE(imp.ok);
    const viki::sch::Netlist nl = viki::sch::buildNetlist(*imp.document);

    const QString out = dir.filePath(QStringLiteral("board.NET"));
    const viki::sch::NetExportResult r =
        viki::sch::writeProtelNetlist(nl, out, QStringLiteral("two_resistors"));
    REQUIRE(r.ok);
    CHECK(r.components == 2);
    CHECK(r.nets == 3);
    CHECK(r.pins == 4);
    CHECK(r.bytes > 100);

    const QString text = readAll(out);
    CHECK(text.startsWith(QStringLiteral("[")));
    CHECK(text.contains(QStringLiteral("[Components]")));
    CHECK(text.contains(QStringLiteral("[Designators]")));
    CHECK(text.contains(QStringLiteral("[Nets]")));
    CHECK(text.contains(QStringLiteral("R1|Resistor_SMD:R_0805_2012Metric")));
    CHECK(text.contains(QStringLiteral("GND|R2-2")));
    CHECK(text.contains(QStringLiteral("VIN|R1-1")));
    // No date/time: two exports of one design must be byte-identical.
    CHECK_FALSE(text.contains(QStringLiteral("Date=")));
}

TEST_CASE("netlist export: kicad s-expression parses back to the same nets", "[sch][s4]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    viki::KicadSchImportResult imp = viki::importKicadSch(writeFixture(dir));
    REQUIRE(imp.ok);
    const viki::sch::Netlist nl = viki::sch::buildNetlist(*imp.document);

    const QString a = dir.filePath(QStringLiteral("a.kicad_net"));
    const QString b = dir.filePath(QStringLiteral("b.kicad_net"));
    REQUIRE(viki::sch::writeKicadNetlist(nl, a, QStringLiteral("two_resistors")).ok);
    REQUIRE(viki::sch::writeKicadNetlist(nl, b, QStringLiteral("two_resistors")).ok);

    const QString text = readAll(a);
    CHECK(text.startsWith(QStringLiteral("(export (version \"E\")")));
    CHECK(text.contains(QStringLiteral("(comp (ref \"R1\")")));
    CHECK(text.contains(QStringLiteral("(node (ref \"R1\") (pin \"1\"))")));
    CHECK(text.contains(QStringLiteral("(net (code \"1\") (name \"GND\")")));
    // Determinism is part of the contract: the whole point of an export is that
    // a third party can diff it.
    CHECK(readAll(a) == readAll(b));
}

TEST_CASE("netlist export: an unknown format is refused by name", "[sch][s4]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    viki::KicadSchImportResult imp = viki::importKicadSch(writeFixture(dir));
    REQUIRE(imp.ok);
    const viki::sch::Netlist nl = viki::sch::buildNetlist(*imp.document);

    const viki::sch::NetExportResult r =
        viki::sch::writeNetlist(nl, dir.filePath(QStringLiteral("x.orcad")),
                                QStringLiteral("orcad"));
    CHECK_FALSE(r.ok);
    CHECK(r.error.contains(QStringLiteral("orcad")));
    CHECK(viki::sch::netlistFormatForPath(QStringLiteral("/tmp/a.NET"))
          == QStringLiteral("protel"));
    CHECK(viki::sch::netlistFormatForPath(QStringLiteral("/tmp/a.kicad_net"))
          == QStringLiteral("kicad"));
}

TEST_CASE("plot: svg carries paths and text, at 1:1 millimetres", "[sch][s4]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    viki::KicadSchImportResult imp = viki::importKicadSch(writeFixture(dir));
    REQUIRE(imp.ok);

    const QString out = dir.filePath(QStringLiteral("sheet.svg"));
    const viki::sch::SchPlotResult r = viki::sch::plotSchToSvg(*imp.document, out);
    REQUIRE(r.ok);
    CHECK(r.entities == 10);
    CHECK(r.strokes > 0);
    CHECK(r.texts == 2);
    // 100 mm label anchor to 90 mm: the page is about 30 mm wide. A fitted page
    // would be A4 here, so the number is the proof that nothing was scaled.
    CHECK(r.widthMm > 25.0);
    CHECK(r.widthMm < 60.0);

    const QString text = readAll(out);
    CHECK(text.startsWith(QStringLiteral("<?xml")));
    CHECK(text.contains(QStringLiteral("<svg")));
    CHECK(text.contains(QStringLiteral("<path")));
    CHECK(text.contains(QStringLiteral("<text")));
    CHECK(text.contains(QStringLiteral("mm\"")));
}

TEST_CASE("plot: pdf and dxf are produced, an unknown extension is refused", "[sch][s4]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    viki::KicadSchImportResult imp = viki::importKicadSch(writeFixture(dir));
    REQUIRE(imp.ok);

    const QString pdf = dir.filePath(QStringLiteral("sheet.pdf"));
    const viki::sch::SchPlotResult rp = viki::sch::plotSchToPdf(*imp.document, pdf);
    REQUIRE(rp.ok);
    CHECK(rp.bytes > 1000);
    CHECK(readAll(pdf).startsWith(QStringLiteral("%PDF")));

    const QString dxf = dir.filePath(QStringLiteral("sheet.dxf"));
    const viki::sch::SchPlotResult rd = viki::sch::plotSchToDxf(*imp.document, dxf);
    REQUIRE(rd.ok);
    CHECK(rd.bytes > 1000);
    CHECK(readAll(dxf).contains(QStringLiteral("ENTITIES")));

    const viki::sch::SchPlotResult bad =
        viki::sch::plotSch(*imp.document, dir.filePath(QStringLiteral("sheet.png")));
    CHECK_FALSE(bad.ok);
    CHECK(bad.error.contains(QStringLiteral("png")));
}
