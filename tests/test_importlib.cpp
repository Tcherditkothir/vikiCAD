#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>

#include <zlib.h>

#include "AltiumLibFixture.h"
#include "cmd/CommandContext.h"
#include "cmd/CommandProcessor.h"
#include "doc/Document.h"
#include "doc/SelectionSet.h"
#include "io/ComponentArchive.h"
#include "io/ComponentLibrary.h"
#include "io/ZipArchive.h"
#include "io/altium/CfbWriter.h"
#include "pcb/FootprintLib.h"
#include "sch/SymbolLib.h"

// LIB-7 — IMPORTLIB: a REAL COMPONENT PACKAGE (UltraLibrarian/SnapEDA shape) in.
//
// What is pinned here, in the order the command works:
//  * the ZIP DOOR reads stored and deflated entries, verifies the CRC the format
//    states, and refuses (by name) an encrypted archive, a corrupt entry and an
//    entry whose name would climb out of the extraction folder;
//  * the INVENTORY names the formats, the STEP and the PDF before anything is
//    imported, and the PLAN applies the written priority (Altium first, KiCad
//    second) — including the package that has NEITHER, which is refused with the
//    formats it does hold named;
//  * the COMPARISON goes by DESIGNATOR (never by index) and calls a shift a
//    disagreement, with the worst pad named;
//  * the ENTRY is written as native `.vkd` documents, the 3D reference travels in
//    the block, the trio index is DERIVED from the files, and both library
//    readers find what was written;
//  * the COMMAND, driven through the single CommandProcessor, imports a ZIP end
//    to end and reports FOOTCHECK on what it wrote.
//
// The Altium fixture is GENERATED at run time by our own CfbWriter (the same
// fixture tests/AltiumLibFixture.h gives test_pcblib.cpp) and the KiCad one is a
// text footprint stated here: no vendor byte is committed by this file.

using namespace viki;
using Catch::Approx;

namespace {

// ------------------------------------------------------------------ the ZIP
// A minimal ZIP WRITER for the test's own archives: stored and raw-deflate
// entries, exact CRC, no data descriptor. It exists so the reader is judged on
// bytes this file builds and knows — never on a binary fixture nobody can read.
struct ZipPart {
    QByteArray name;
    QByteArray data;
    bool deflate = false;
    quint16 flags = 0;   // set bit 0 to state "encrypted"
    quint16 method = 0xFFFF; // override the method the writer would state
};

void put16(QByteArray& b, quint16 v)
{
    b.append(char(v & 0xFF));
    b.append(char((v >> 8) & 0xFF));
}

void put32le(QByteArray& b, quint32 v)
{
    for (int i = 0; i < 4; ++i)
        b.append(char((v >> (8 * i)) & 0xFF));
}

quint32 crcOf(const QByteArray& data)
{
    return quint32(crc32(crc32(0L, Z_NULL, 0),
                         reinterpret_cast<const Bytef*>(data.constData()), uInt(data.size())));
}

QByteArray rawDeflate(const QByteArray& in)
{
    z_stream s{};
    if (deflateInit2(&s, Z_BEST_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        return {};
    QByteArray out(deflateBound(&s, uLong(in.size())), '\0');
    s.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.constData()));
    s.avail_in = uInt(in.size());
    s.next_out = reinterpret_cast<Bytef*>(out.data());
    s.avail_out = uInt(out.size());
    const int rc = deflate(&s, Z_FINISH);
    const int produced = int(out.size()) - int(s.avail_out);
    deflateEnd(&s);
    if (rc != Z_STREAM_END)
        return {};
    out.resize(produced);
    return out;
}

QByteArray makeZip(const std::vector<ZipPart>& parts)
{
    QByteArray out;
    struct Central {
        QByteArray name;
        quint16 flags = 0;
        quint16 method = 0;
        quint32 crc = 0;
        quint32 comp = 0;
        quint32 uncomp = 0;
        quint32 offset = 0;
    };
    std::vector<Central> central;
    for (const ZipPart& p : parts) {
        Central c;
        c.name = p.name;
        c.flags = p.flags;
        c.method = p.deflate ? 8 : 0;
        if (p.method != 0xFFFF)
            c.method = p.method;
        c.crc = crcOf(p.data);
        const QByteArray payload = p.deflate ? rawDeflate(p.data) : p.data;
        c.comp = quint32(payload.size());
        c.uncomp = quint32(p.data.size());
        c.offset = quint32(out.size());
        put32le(out, 0x04034b50u); // local file header
        put16(out, 20);
        put16(out, c.flags);
        put16(out, c.method);
        put16(out, 0); // time
        put16(out, 0); // date
        put32le(out, c.crc);
        put32le(out, c.comp);
        put32le(out, c.uncomp);
        put16(out, quint16(c.name.size()));
        put16(out, 0); // extra
        out.append(c.name);
        out.append(payload);
        central.push_back(std::move(c));
    }
    const quint32 cdStart = quint32(out.size());
    for (const Central& c : central) {
        put32le(out, 0x02014b50u); // central directory header
        put16(out, 20);            // version made by
        put16(out, 20);            // version needed
        put16(out, c.flags);
        put16(out, c.method);
        put16(out, 0);
        put16(out, 0);
        put32le(out, c.crc);
        put32le(out, c.comp);
        put32le(out, c.uncomp);
        put16(out, quint16(c.name.size()));
        put16(out, 0); // extra
        put16(out, 0); // comment
        put16(out, 0); // disk
        put16(out, 0); // internal attrs
        put32le(out, 0); // external attrs
        put32le(out, c.offset);
        out.append(c.name);
    }
    const quint32 cdSize = quint32(out.size()) - cdStart;
    put32le(out, 0x06054b50u); // end of central directory
    put16(out, 0);
    put16(out, 0);
    put16(out, quint16(central.size()));
    put16(out, quint16(central.size()));
    put32le(out, cdSize);
    put32le(out, cdStart);
    put16(out, 0); // comment length
    return out;
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    const QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(bytes) == bytes.size();
}

QByteArray readFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

// --------------------------------------------------------------- the fixtures
struct PadSpec {
    const char* designator;
    double x;
    double y;
    double w;
    double h;
};

// Four pads of the synthetic Altium library: asymmetric and off-centre, so a
// reader that "finds" the anchor as a centroid answers wrong.
const std::vector<PadSpec>& sotPads()
{
    static const std::vector<PadSpec> pads = {
        {"1", -3.015, 2.300, 1.98, 0.93},
        {"2", -3.015, 0.000, 1.98, 0.93},
        {"3", -3.015, -2.300, 1.98, 0.93},
        {"4", 3.015, 0.000, 1.98, 3.23},
    };
    return pads;
}

// A `.PcbLib` built by OUR CfbWriter, with the pads stated above.
QByteArray syntheticPcbLib(const QString& footprintName, const std::vector<PadSpec>& pads)
{
    QByteArray data;
    QByteArray nameRec;
    nameRec.append(char(0x11));
    nameRec.append(footprintName.toLatin1());
    put32le(data, quint32(nameRec.size()));
    data += nameRec;
    for (const PadSpec& p : pads)
        data += altiumfixture::padRecord(p.designator, Vec2d{p.x, p.y}, Vec2d{p.w, p.h});
    data += altiumfixture::trackRecord(33, Vec2d{-1.75, -3.25}, Vec2d{1.75, -3.25}, 0.127);

    QByteArray header;
    put32le(header, quint32(pads.size() + 1)); // pads + the track

    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeader"),
                       QByteArray("PCB 6.0 Binary Library File")});
    streams.push_back({QStringLiteral("Library/Header"), QByteArray(4, '\0')});
    streams.push_back({QStringLiteral("Library/Data"),
                       altiumfixture::propRecord("|KIND=Protel_Advanced_PCB_Library|VERSION=3.00|"
                                                 "V9_MASTERSTACK_NAME=Master layer stack")});
    streams.push_back({QStringLiteral("Library/EmbeddedFonts"), QByteArray(4, '\0')});
    streams.push_back({footprintName + QStringLiteral("/Header"), header});
    streams.push_back({footprintName + QStringLiteral("/Data"), data});
    streams.push_back({footprintName + QStringLiteral("/Parameters"),
                       altiumfixture::propRecord("|PATTERN=TEST-SOT|HEIGHT=1.8mm|"
                                                 "DESCRIPTION=importlib fixture")});
    QByteArray out;
    QString error;
    REQUIRE(altium::writeCfb(streams, out, error));
    return out;
}

// A `.kicad_mod` stating the SAME pads, in KiCad's Y-DOWN frame (the reader flips
// Y once, at the boundary). `shiftX` moves one pad so the comparison has a real
// disagreement to find.
QString kicadModText(const QString& name, const std::vector<PadSpec>& pads, double shiftX = 0.0)
{
    QString out = QStringLiteral("(footprint \"%1\"\n"
                                 "  (version 20221018) (generator importlib-test)\n"
                                 "  (layer \"F.Cu\")\n"
                                 "  (descr \"importlib fixture\") (tags \"fixture\")\n"
                                 "  (attr smd)\n")
                      .arg(name);
    for (size_t i = 0; i < pads.size(); ++i) {
        const PadSpec& p = pads[i];
        const double x = p.x + (i == 1 ? shiftX : 0.0);
        out += QStringLiteral("  (pad \"%1\" smd rect (at %2 %3) (size %4 %5)\n"
                              "    (layers \"F.Cu\" \"F.Paste\" \"F.Mask\"))\n")
                   .arg(QString::fromUtf8(p.designator))
                   .arg(x, 0, 'f', 4)
                   .arg(-p.y, 0, 'f', 4) // Y flip: the file states Y DOWN
                   .arg(p.w, 0, 'f', 4)
                   .arg(p.h, 0, 'f', 4);
    }
    out += QStringLiteral("  (fp_rect (start -4.5 -3.5) (end 4.5 3.5)\n"
                          "    (stroke (width 0.05) (type solid)) (fill no) (layer \"F.CrtYd\"))\n"
                          "))\n");
    return out;
}

// A package folder with one component in the shape the vendors ship it.
QString makePackageFolder(const QString& root, const std::vector<PadSpec>& pads,
                          bool withAltium, bool withKicad, bool withStep, bool withPdf,
                          double kicadShiftX = 0.0)
{
    if (withAltium) {
        REQUIRE(writeFile(QDir(root).filePath(QStringLiteral("Altium/TEST-SOT.PcbLib")),
                          syntheticPcbLib(QStringLiteral("TEST-SOT"), pads)));
    }
    if (withKicad) {
        REQUIRE(writeFile(QDir(root).filePath(QStringLiteral("KiCad/TEST-SOT.kicad_mod")),
                          kicadModText(QStringLiteral("TEST-MOD"), pads, kicadShiftX)
                              .toUtf8()));
    }
    if (withStep)
        REQUIRE(writeFile(QDir(root).filePath(QStringLiteral("3D/TEST-SOT.stp")),
                          QByteArray("ISO-10303-21;\nENDSEC;\n")));
    if (withPdf)
        REQUIRE(writeFile(QDir(root).filePath(QStringLiteral("TEST-SOT.pdf")),
                          QByteArray("%PDF-1.4\n%%EOF\n")));
    return root;
}

} // namespace

// ---------------------------------------------------------------------- ZIP

TEST_CASE("importlib: the ZIP door reads stored and deflated entries and verifies the CRC",
          "[importlib][zip]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("package.zip"));
    std::vector<ZipPart> parts;
    parts.push_back({QByteArray("readme.txt"), QByteArray("hello"), false, 0, 0xFFFF});
    parts.push_back({QByteArray("deep/body.bin"), QByteArray(5000, 'Z'), true, 0, 0xFFFF});
    REQUIRE(writeFile(path, makeZip(parts)));

    const io::ZipArchive zip = io::readZipArchive(path);
    INFO(zip.error.toStdString());
    REQUIRE(zip.ok);
    CHECK(zip.fileCount() == 2);
    CHECK(zip.totalUncompressed() == 5005);

    QByteArray out;
    QString error;
    REQUIRE(io::readZipEntry(zip, *zip.find(QStringLiteral("readme.txt")), out, &error));
    CHECK(out == QByteArray("hello"));
    REQUIRE(io::readZipEntry(zip, *zip.find(QStringLiteral("deep/body.bin")), out, &error));
    CHECK(out.size() == 5000);

    // A single flipped byte in the compressed payload must be REFUSED by the
    // CRC the format itself states — a reader that skips it cannot tell a good
    // archive from a damaged one.
    QByteArray damaged = readFile(path);
    // The stored entry's payload is 'hello': flip its first byte.
    const int hello = damaged.indexOf("hello");
    REQUIRE(hello > 0);
    damaged[hello] = 'H';
    const QString broken = dir.filePath(QStringLiteral("broken.zip"));
    REQUIRE(writeFile(broken, damaged));
    const io::ZipArchive badZip = io::readZipArchive(broken);
    REQUIRE(badZip.ok);
    CHECK_FALSE(io::readZipEntry(badZip, *badZip.find(QStringLiteral("readme.txt")), out, &error));
    CHECK(error.contains(QStringLiteral("CRC32")));
}

TEST_CASE("importlib: an entry that climbs out of the folder is refused, not renamed",
          "[importlib][zip]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("evil.zip"));
    std::vector<ZipPart> parts;
    parts.push_back({QByteArray("../evil.txt"), QByteArray("pwned"), false, 0, 0xFFFF});
    REQUIRE(writeFile(path, makeZip(parts)));
    const io::ZipArchive zip = io::readZipArchive(path);
    REQUIRE(zip.ok);
    const QString target = dir.filePath(QStringLiteral("out"));
    QStringList written;
    QString error;
    CHECK_FALSE(io::extractZipArchive(zip, target, &written, &error));
    CHECK(error.contains(QStringLiteral("climbs out")));
    CHECK(written.isEmpty());
}

TEST_CASE("importlib: an encrypted archive is refused at the directory", "[importlib][zip]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("secret.zip"));
    std::vector<ZipPart> parts;
    parts.push_back({QByteArray("secret.txt"), QByteArray("x"), false, 0x0001, 0xFFFF});
    REQUIRE(writeFile(path, makeZip(parts)));
    const io::ZipArchive zip = io::readZipArchive(path);
    CHECK_FALSE(zip.ok);
    CHECK(zip.error.contains(QStringLiteral("encrypted")));
}

// ---------------------------------------------------------- inventory and plan

TEST_CASE("importlib: the inventory names the formats and the plan applies the written priority",
          "[importlib][package]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString pkg = makePackageFolder(dir.filePath(QStringLiteral("pkg")), sotPads(),
                                          /*altium*/ true, /*kicad*/ true, /*step*/ true,
                                          /*pdf*/ true);
    const io::Package package = io::openPackage(pkg);
    INFO(package.error.toStdString());
    REQUIRE(package.ok);
    CHECK_FALSE(package.zipped);
    CHECK(package.count(io::PackageFormat::AltiumFootprintLibrary) == 1);
    CHECK(package.count(io::PackageFormat::KicadFootprint) == 1);
    CHECK(package.count(io::PackageFormat::Step) == 1);
    CHECK(package.count(io::PackageFormat::Pdf) == 1);

    const QString inventory = package.inventoryLines().join(QStringLiteral("\n"));
    CHECK(inventory.contains(QStringLiteral("pcblib 1")));
    CHECK(inventory.contains(QStringLiteral("kicad_mod 1")));
    CHECK(inventory.contains(QStringLiteral("step 1")));
    CHECK(inventory.contains(QStringLiteral("pdf 1")));
    CHECK(inventory.contains(QStringLiteral("Altium/TEST-SOT.PcbLib")));

    const io::PackagePlan plan = io::planPackage(package);
    CHECK(plan.primaryFootprint == io::PackageFormat::AltiumFootprintLibrary);
    CHECK(plan.twinFootprint == io::PackageFormat::KicadFootprint);
    CHECK(plan.primaryFootprints.size() == 1);
    CHECK(plan.twinFootprints.size() == 1);
    CHECK(plan.steps.size() == 1);
    CHECK(plan.pdfs.size() == 1);
    CHECK(plan.symbol == io::PackageFormat::Other);
}

TEST_CASE("importlib: a package with a KiCad footprint only falls back to it",
          "[importlib][package]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString pkg = makePackageFolder(dir.filePath(QStringLiteral("pkg")), sotPads(),
                                          /*altium*/ false, /*kicad*/ true, /*step*/ true,
                                          /*pdf*/ false);
    const io::Package package = io::openPackage(pkg);
    REQUIRE(package.ok);
    const io::PackagePlan plan = io::planPackage(package);
    CHECK(plan.primaryFootprint == io::PackageFormat::KicadFootprint);
    CHECK(plan.twinFootprint == io::PackageFormat::Other);
    CHECK(plan.twinFootprints.empty());
    // The facts the package does NOT state are named, not filled in.
    const QString notes = plan.notes.join(QStringLiteral("\n"));
    CHECK(notes.contains(QStringLiteral("no symbol library")));
    CHECK(notes.contains(QStringLiteral("no PDF datasheet")));
}

TEST_CASE("importlib: a package with no footprint format is refused by name, with what it holds",
          "[importlib][package]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString root = dir.filePath(QStringLiteral("pkg"));
    REQUIRE(writeFile(QDir(root).filePath(QStringLiteral("EAGLE/TEST.lbr")), QByteArray("<xml/>")));
    const io::Package package = io::openPackage(root);
    REQUIRE(package.ok);
    const io::PackagePlan plan = io::planPackage(package);
    CHECK_FALSE(plan.hasFootprintSource());
    const QString notes = plan.notes.join(QStringLiteral("\n"));
    CHECK(notes.contains(QStringLiteral("no Altium footprint library")));
    CHECK(notes.contains(QStringLiteral("eagle")));
}

// ------------------------------------------------------------- the comparison

TEST_CASE("importlib: the comparison goes by designator, and a shifted pad is a DISAGREEMENT",
          "[importlib][compare]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString altiumPath = dir.filePath(QStringLiteral("Altium/TEST-SOT.PcbLib"));
    REQUIRE(writeFile(altiumPath, syntheticPcbLib(QStringLiteral("TEST-SOT"), sotPads())));

    std::vector<io::NativeFootprint> fromAltium;
    QString error;
    REQUIRE(io::readFootprintSource(altiumPath, io::PackageFormat::AltiumFootprintLibrary,
                                    fromAltium, &error));
    REQUIRE(fromAltium.size() == 1);
    CHECK(fromAltium.front().pads == 4);

    // Identical geometry stated in KiCad's vocabulary: the two formats AGREE.
    const QString samePath = dir.filePath(QStringLiteral("KiCad/SAME.kicad_mod"));
    REQUIRE(writeFile(samePath, kicadModText(QStringLiteral("SAME-MOD"), sotPads()).toUtf8()));
    std::vector<io::NativeFootprint> same;
    REQUIRE(io::readFootprintSource(samePath, io::PackageFormat::KicadFootprint, same, &error));
    REQUIRE(same.size() == 1);
    const io::FootprintComparison agreeing =
        io::compareFootprints(fromAltium.front(), same.front(), 0.01);
    INFO(agreeing.onlyInA.join(',').toStdString() << " / "
         << agreeing.onlyInB.join(',').toStdString());
    CHECK(agreeing.aPads == 4);
    CHECK(agreeing.bPads == 4);
    CHECK(agreeing.shared == 4);
    CHECK(agreeing.countsAgree());
    CHECK(agreeing.maxCentreDeltaMm == Approx(0.0).margin(1e-6));
    CHECK(agreeing.verdict() == QStringLiteral("agree"));

    // One pad moved by 0.2 mm: same count, same designators, and the position
    // says the two formats disagree — which is INFORMATION, not a detail.
    const QString shiftedPath = dir.filePath(QStringLiteral("KiCad/SHIFTED.kicad_mod"));
    REQUIRE(writeFile(shiftedPath,
                      kicadModText(QStringLiteral("SHIFTED-MOD"), sotPads(), 0.2).toUtf8()));
    std::vector<io::NativeFootprint> shifted;
    REQUIRE(io::readFootprintSource(shiftedPath, io::PackageFormat::KicadFootprint, shifted,
                                    &error));
    const io::FootprintComparison disagreeing =
        io::compareFootprints(fromAltium.front(), shifted.front(), 0.01);
    CHECK(disagreeing.shared == 4);
    CHECK(disagreeing.maxCentreDeltaMm == Approx(0.2).margin(1e-6));
    CHECK(disagreeing.worstPad == QStringLiteral("2"));
    CHECK(disagreeing.verdict() == QStringLiteral("DISAGREE"));
}

// ------------------------------------------------------------------ the entry

TEST_CASE("importlib: a KiCad-only package writes a native entry both readers resolve",
          "[importlib][entry]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString pkg = makePackageFolder(dir.filePath(QStringLiteral("pkg")), sotPads(),
                                          /*altium*/ false, /*kicad*/ true, /*step*/ true,
                                          /*pdf*/ true);
    const io::Package package = io::openPackage(pkg);
    REQUIRE(package.ok);
    const io::PackagePlan plan = io::planPackage(package);
    REQUIRE(plan.hasFootprintSource());

    std::vector<io::NativeFootprint> footprints;
    QString error;
    REQUIRE(io::readFootprintSource(plan.primaryFootprints.front().path,
                                    plan.primaryFootprint, footprints, &error));
    REQUIRE(footprints.size() == 1);

    const QString library = dir.filePath(QStringLiteral("library"));
    pcb::FootprintModelRef model;
    model.path = QStringLiteral("../3d/TEST-MOD_TEST-SOT.stp");
    model.source = QStringLiteral("kicad_mod");
    model.embedded = true;
    REQUIRE(writeFile(QDir(library).filePath(QStringLiteral("3d/TEST-MOD_TEST-SOT.stp")),
                      QByteArray("ISO-10303-21;\nENDSEC;\n")));

    io::NativeFootprintWrite written;
    REQUIRE(io::writeFootprintDocument(footprints.front(), library, model, &written, &error));
    CHECK(written.pads == 4);
    CHECK(written.modelRef == model.path);
    CHECK(QFileInfo::exists(written.path));

    const QJsonObject indexEntry = io::footprintIndexEntry(
        written.path,
        QStringLiteral("footprints/%1").arg(QFileInfo(written.path).fileName()), written.name,
        QStringLiteral("TEST-SYM"), QStringLiteral("TEST-SOT"), &error);
    INFO(error.toStdString());
    REQUIRE_FALSE(indexEntry.isEmpty());
    CHECK(indexEntry.value(QStringLiteral("pads")).toArray().size() == 4);
    CHECK(indexEntry.value(QStringLiteral("model_present")).toBool());
    // LIB-10: WHERE the courtyard was read travels through the index. KiCad is
    // the one format that STATES it — on a layer — and FOOTLIB answers from this
    // index, not from the block, so the layer must be here.
    const QJsonObject court = indexEntry.value(QStringLiteral("courtyard")).toObject();
    CHECK(court.value(QStringLiteral("layer")).toString() == QStringLiteral("F.CrtYd"));
    CHECK(court.value(QStringLiteral("rejected_layer")).toString().isEmpty());
    const QJsonObject trio{
        {QStringLiteral("component"), written.name},
        {QStringLiteral("symbol"), QStringLiteral("TEST-SYM")},
        {QStringLiteral("footprint"), written.name},
        {QStringLiteral("model3d"), QStringLiteral("TEST-SOT")},
    };
    REQUIRE(io::mergeLibraryIndex(library, indexEntry, QJsonObject(), trio, &error));

    // BOTH library readers find what was written, through the index's file path.
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary({library});
    CHECK(lib.warnings.isEmpty());
    const pcb::FootprintEntry* entry = pcb::findFootprint(lib, QStringLiteral("TEST-MOD"));
    REQUIRE(entry != nullptr);
    const pcb::FootprintDefinition def = pcb::loadFootprint(*entry);
    REQUIRE(def.ok);
    const std::vector<pcb::FootprintPad> pads = pcb::readBlockPads(*def.document->blockByName(
        QStringLiteral("TEST-MOD")));
    CHECK(int(pads.size()) == 4);
    CHECK(entry->model.path == model.path);
    CHECK(entry->symbol == QStringLiteral("TEST-SYM"));
    CHECK(entry->model3d == QStringLiteral("TEST-SOT"));
    CHECK(entry->courtyardLayer == QStringLiteral("F.CrtYd"));

    // The index on disk states the trio, and a SECOND component merged into the
    // same folder does not erase the first.
    const QJsonObject index =
        QJsonDocument::fromJson(readFile(QDir(library).filePath(QStringLiteral("index.json"))))
            .object();
    CHECK(index.value(QStringLiteral("footprints")).toArray().size() == 1);
    CHECK(index.value(QStringLiteral("trio")).toArray().size() == 1);
    const QJsonObject second{
        {QStringLiteral("component"), QStringLiteral("ZZ_SECOND")},
        {QStringLiteral("symbol"), QString()},
        {QStringLiteral("footprint"), QStringLiteral("ZZ_SECOND")},
        {QStringLiteral("model3d"), QString()},
    };
    REQUIRE(io::mergeLibraryIndex(library, QJsonObject(), QJsonObject(), second, &error));
    const QJsonObject merged =
        QJsonDocument::fromJson(readFile(QDir(library).filePath(QStringLiteral("index.json"))))
            .object();
    CHECK(merged.value(QStringLiteral("trio")).toArray().size() == 2);
    CHECK(merged.value(QStringLiteral("footprints")).toArray().size() == 1);
}

// ---------------------------------------------------------------- the command

TEST_CASE("importlib: the command imports a ZIP end to end and reports FOOTCHECK",
          "[importlib][command]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString pkg = makePackageFolder(dir.filePath(QStringLiteral("pkg")), sotPads(),
                                          /*altium*/ true, /*kicad*/ true, /*step*/ false,
                                          /*pdf*/ true);
    // The archive is built by this test from the fixture files.
    std::vector<ZipPart> parts;
    parts.push_back({QByteArray("Altium/TEST-SOT.PcbLib"),
                     readFile(QDir(pkg).filePath(QStringLiteral("Altium/TEST-SOT.PcbLib"))),
                     true, 0, 0xFFFF});
    parts.push_back({QByteArray("KiCad/TEST-SOT.kicad_mod"),
                     readFile(QDir(pkg).filePath(QStringLiteral("KiCad/TEST-SOT.kicad_mod"))),
                     true, 0, 0xFFFF});
    parts.push_back({QByteArray("TEST-SOT.pdf"), QByteArray("%PDF-1.4\n"), false, 0, 0xFFFF});
    const QString zipPath = dir.filePath(QStringLiteral("TEST-SOT.zip"));
    REQUIRE(writeFile(zipPath, makeZip(parts)));

    const QString library = dir.filePath(QStringLiteral("library"));
    Document doc;
    SelectionSet selection;
    CommandContext ctx(doc, selection);
    CommandProcessor processor(ctx);
    registerBuiltinCommands(processor);
    const auto result = processor.submit(
        QStringLiteral("IMPORTLIB %1 %2").arg(zipPath, library), /*strict=*/true);
    const QStringList messages = [&ctx]() {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out;
    }();
    const QString all = messages.join(QStringLiteral("\n"));
    INFO(all.toStdString());
    CHECK(result.ok);
    CHECK(all.contains(QStringLiteral("ZIP archive")));
    CHECK(all.contains(QStringLiteral("compare")));
    CHECK(all.contains(QStringLiteral("wrote")));
    CHECK(all.contains(QStringLiteral("FOOTCHECK")));
    CHECK(all.contains(QStringLiteral("entry 'TEST-SOT'")));
    // The archive ships no STEP: the entry is NAMED incomplete, not completed.
    CHECK(all.contains(QStringLiteral("3D model NO")));

    // What was written is a real library: both readers resolve it.
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary({library});
    CHECK(lib.warnings.isEmpty());
    const pcb::FootprintEntry* entry = pcb::findFootprint(lib, QStringLiteral("TEST-SOT"));
    REQUIRE(entry != nullptr);
    // The twin (KiCad, different name) is written as a second native footprint.
    const pcb::FootprintEntry* twin = pcb::findFootprint(lib, QStringLiteral("TEST-MOD"));
    REQUIRE(twin != nullptr);
    CHECK(lib.entries.size() == 2);

    // The command refuses a package with nothing to import, by name.
    CommandContext ctx2(doc, selection);
    CommandProcessor processor2(ctx2);
    registerBuiltinCommands(processor2);
    const QString empty = dir.filePath(QStringLiteral("empty"));
    REQUIRE(writeFile(QDir(empty).filePath(QStringLiteral("Readme.html")), QByteArray("<html/>")));
    const auto refused = processor2.submit(
        QStringLiteral("IMPORTLIB %1 %2").arg(empty, dir.filePath(QStringLiteral("nope"))),
        /*strict=*/true);
    QString refusedText;
    for (const QString& m : ctx2.messages())
        refusedText += m + QLatin1Char('\n');
    INFO(refusedText.toStdString());
    // A refusal states itself in `messages` (the framework's contract: ok is
    // about the line being understood, not about work done).
    CHECK(refusedText.contains(QStringLiteral("REFUSED")));
    CHECK_FALSE(QFileInfo::exists(dir.filePath(QStringLiteral("nope/index.json"))));
}

TEST_CASE("importlib: a symbol library in the package lands in the library and the trio",
          "[importlib][entry][symbol]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString root = dir.filePath(QStringLiteral("pkg"));
    // A KiCad symbol library with one two-pin symbol that states its footprint.
    const QString symbolText = QStringLiteral(
        "(kicad_symbol_lib (version 20211014) (generator importlib-test)\n"
        "  (symbol \"TEST-SYM\" (in_bom yes) (on_board yes)\n"
        "    (property \"Reference\" \"U\" (at 0 0 0) (effects (font (size 1.27 1.27))))\n"
        "    (property \"Value\" \"TEST\" (at 0 -2.54 0) (effects (font (size 1.27 1.27))))\n"
        "    (property \"Footprint\" \"TEST-MOD\" (at 0 0 0) (effects (font (size 1.27 1.27)) "
        "hide))\n"
        "    (symbol \"TEST-SYM_0_1\"\n"
        "      (rectangle (start -5.08 2.54) (end 5.08 -2.54) (stroke (width 0.254) (type "
        "default)) (fill (type background)))\n"
        "      (pin passive line (at -7.62 0 0) (length 2.54)\n"
        "        (name \"A\" (effects (font (size 1.27 1.27))))\n"
        "        (number \"1\" (effects (font (size 1.27 1.27)))))\n"
        "      (pin passive line (at 7.62 0 180) (length 2.54)\n"
        "        (name \"B\" (effects (font (size 1.27 1.27))))\n"
        "        (number \"2\" (effects (font (size 1.27 1.27))))))))\n");
    REQUIRE(writeFile(QDir(root).filePath(QStringLiteral("KiCad/TEST-SYM.kicad_sym")),
                      symbolText.toUtf8()));
    REQUIRE(writeFile(QDir(root).filePath(QStringLiteral("KiCad/TEST-MOD.kicad_mod")),
                      kicadModText(QStringLiteral("TEST-MOD"), sotPads()).toUtf8()));

    const io::Package package = io::openPackage(root);
    REQUIRE(package.ok);
    const io::PackagePlan plan = io::planPackage(package);
    CHECK(plan.symbol == io::PackageFormat::KicadSymbol);
    REQUIRE(plan.symbols.size() == 1);

    std::vector<io::NativeSymbol> symbols;
    QString error;
    QStringList notes;
    REQUIRE(io::readSymbolSource(plan.symbols.front().path, plan.symbol, symbols, &error,
                                 &notes));
    REQUIRE(symbols.size() == 1);
    CHECK(symbols.front().name == QStringLiteral("TEST-SYM"));
    CHECK(symbols.front().pins.size() == 2);

    const QString library = dir.filePath(QStringLiteral("library"));
    io::NativeSymbolWrite written;
    REQUIRE(io::writeSymbolDocument(symbols.front(), library, &written, &error));
    CHECK(written.pins == 2);
    const QJsonObject symbolEntry = io::symbolIndexEntry(
        written.path, QStringLiteral("symbols/%1").arg(QFileInfo(written.path).fileName()),
        symbols.front(), QStringLiteral("TEST-MOD"), &error);
    REQUIRE_FALSE(symbolEntry.isEmpty());
    CHECK(symbolEntry.value(QStringLiteral("footprint")).toString()
          == symbols.front().footprint);
    CHECK(symbolEntry.value(QStringLiteral("prefix")).toString() == QStringLiteral("U"));

    const QJsonObject trio{
        {QStringLiteral("component"), QStringLiteral("TEST-MOD")},
        {QStringLiteral("symbol"), symbols.front().name},
        {QStringLiteral("footprint"), QStringLiteral("TEST-MOD")},
        {QStringLiteral("model3d"), QString()},
    };
    REQUIRE(io::mergeLibraryIndex(library, QJsonObject(), symbolEntry, trio, &error));
    const sch::SymbolLibrary symbolLib = sch::scanSymbolLibrary({library});
    CHECK(symbolLib.warnings.isEmpty());
    const sch::SymbolEntry* entry = sch::findSymbol(symbolLib, QStringLiteral("TEST-SYM"));
    REQUIRE(entry != nullptr);
    CHECK(entry->footprint == QStringLiteral("TEST-MOD"));

    const pcb::FootprintLibrary footLib = pcb::scanFootprintLibrary({library});
    CHECK(footLib.entries.empty()); // no footprint was written here — and no false one
}
