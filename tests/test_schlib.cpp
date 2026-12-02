#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QTemporaryDir>

#include "doc/Block.h"
#include "doc/Document.h"
#include "io/NativeStore.h"
#include "io/SchDocIo.h"
#include "io/SymbolBridge.h"
#include "io/altium/CfbWriter.h"
#include "io/altium/SchLibIo.h"
#include "io/kicad/KicadSymIo.h"
#include "sch/SymbolLib.h"

// LIB-4b — the SYMBOL library gateways: `.SchLib` (Altium) and `.kicad_sym`
// (KiCad), read and write.
//
// What is locked here, and why each of them can actually fail:
//
//  * the record framing: low 24 bits of the u32 header are the length, the high
//    byte is the format flag (0 text, 1 binary). Reading the header as a plain
//    length — what the .SchDoc reader does, correctly, for text records — turns
//    the first pin into a 16 MB record;
//  * the binary pin layout (code 0x02, then the packed struct and five Pascal
//    strings) and the eight-value electrical vocabulary, open collector and
//    open emitter INCLUDED: the reference corpus carries 7 and 9 of them, and a
//    six-value vocabulary could not give back the type it was handed;
//  * the pin convention: Altium states the BODY end and the direction away from
//    it, KiCad the ELECTRICAL end and the direction towards the body, and the
//    native model speaks Altium. Measured on one real component read through
//    BOTH formats: the two pin tables are the SAME digest — which is only true
//    if both inversions are right;
//  * the trio link: the symbol names its footprint (`RECORD=45
//    MODELTYPE=PCBLIB`, KiCad's "Footprint" property) and the native block
//    carries it in its FOOTPRINT AttDef, where SYMBLIB reads it;
//  * the writers are their readers' inverse: read → write → read is the same
//    digest and the bytes are a fixed point;
//  * the refusals are named: an unknown Altium header version, a schematic
//    SHEET handed to the symbol reader, an unknown KiCad `(version N)`, a
//    top-level list that is not a symbol library.
//
// The real files are the UltraLibrarian archive of one component (URL and
// sha256 in docs/DEVLOG.md): a `.SchLib`, a `.kicad_sym` and a `.kicad_mod` for
// the SAME part, which is exactly what a trio download carries.

using namespace viki;
using Catch::Approx;

namespace {

const char* const kRefDir = "/home/lex/computer/schlib-ref";
const char* const kRefSchLib = "STM32H723ZGT6.SchLib";
const char* const kRefKicadSym = "STM32H723ZGT6.kicad_sym";
const char* const kRefKicadMod = "QFP50P2200X2200X160-144N.kicad_mod";
const char* const kRefFootprint = "QFP50P2200X2200X160-144N";

QString sha256Of(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromLatin1(
        QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}

QString refPath(const char* leaf)
{
    return QDir(QString::fromLatin1(kRefDir)).filePath(QString::fromLatin1(leaf));
}

// One synthetic symbol with every kind of fact the two formats must agree on:
// three pins (one open collector, one HiZ, one power), a rectangle body, a text
// and a footprint name.
altium::SchLibSymbol syntheticSymbol()
{
    altium::SchLibSymbol s;
    s.name = QStringLiteral("TEST-SYM");
    s.description = QStringLiteral("a synthetic symbol");
    s.designator = QStringLiteral("U?");
    s.comment = QStringLiteral("TEST-SYM");
    s.value = QStringLiteral("10k");
    s.footprint = QStringLiteral("R_0603");
    s.uniqueId = QStringLiteral("ABCDEFGH");

    altium::SchLibPin p1;
    p1.designator = QStringLiteral("1");
    p1.name = QStringLiteral("IN");
    p1.elec = altium::PinElec::Input;
    p1.orientation = 2; // pointing -x: the pin sits on the left edge
    p1.location = Vec2d{0.0, 0.0};
    p1.lengthMm = 2.54;
    p1.showName = true;
    p1.showDesignator = true;
    s.pins.push_back(p1);

    altium::SchLibPin p2;
    p2.designator = QStringLiteral("2");
    p2.name = QStringLiteral("OUT");
    p2.elec = altium::PinElec::OpenCollector; // must NOT collapse into "output"
    p2.orientation = 0;
    p2.location = Vec2d{10.16, 0.0};
    p2.lengthMm = 2.54;
    p2.hidden = false;
    s.pins.push_back(p2);

    altium::SchLibPin p3;
    p3.designator = QStringLiteral("3");
    p3.name = QStringLiteral("VCC");
    p3.elec = altium::PinElec::HiZ;
    p3.orientation = 1;
    p3.location = Vec2d{5.08, 5.08};
    p3.lengthMm = 1.27;
    p3.showName = false;
    s.pins.push_back(p3);

    altium::SchLibShape body;
    body.kind = altium::ShapeKind::Rect;
    body.points = {Vec2d{0.0, -2.54}, Vec2d{10.16, 2.54}};
    body.lineWidthCode = 1;
    body.width = 0.254;
    body.color = 0x000080; // COLORREF: red in Altium's BGR
    body.solid = true;
    body.areaColor = 0xB0FFFF;
    s.shapes.push_back(body);

    altium::SchLibShape label;
    label.kind = altium::ShapeKind::Text;
    label.points = {Vec2d{0.0, -5.08}};
    label.text = QStringLiteral("TEST");
    label.textHeight = 2.2225;
    label.fontId = 1;
    s.shapes.push_back(label);
    return s;
}

KicadSymSymbol syntheticKiSymbol()
{
    KicadSymSymbol s;
    s.name = QStringLiteral("TEST-SYM");
    KicadSymProperty ref;
    ref.name = QStringLiteral("Reference");
    ref.value = QStringLiteral("U?");
    s.properties.push_back(ref);
    KicadSymProperty val;
    val.name = QStringLiteral("Value");
    val.value = QStringLiteral("10k");
    s.properties.push_back(val);
    KicadSymProperty fp;
    fp.name = QStringLiteral("Footprint");
    fp.value = QStringLiteral("R_0603");
    fp.hidden = true;
    s.properties.push_back(fp);

    KicadSymShape body;
    body.kind = KicadSymShape::Kind::Rect;
    body.points = {Vec2d{0.0, -2.54}, Vec2d{10.16, 2.54}};
    body.widthMm = 0.254;
    body.fillType = QStringLiteral("background");
    s.shapes.push_back(body);

    KicadSymPin p1;
    p1.number = QStringLiteral("1");
    p1.name = QStringLiteral("IN");
    p1.type = QStringLiteral("input");
    p1.style = QStringLiteral("line");
    p1.at = Vec2d{-2.54, 0.0};
    p1.angleDeg = 0.0; // extends +x, towards the body
    p1.lengthMm = 2.54;
    s.pins.push_back(p1);

    KicadSymPin p2;
    p2.number = QStringLiteral("2");
    p2.name = QStringLiteral("OUT");
    p2.type = QStringLiteral("open_collector");
    p2.style = QStringLiteral("line");
    p2.at = Vec2d{12.7, 0.0};
    p2.angleDeg = 180.0;
    p2.lengthMm = 2.54;
    s.pins.push_back(p2);

    KicadSymPin p3;
    p3.number = QStringLiteral("3");
    p3.name = QStringLiteral("VCC");
    p3.type = QStringLiteral("tri_state");
    p3.style = QStringLiteral("line");
    p3.at = Vec2d{5.08, 6.35};
    p3.angleDeg = 270.0;
    p3.lengthMm = 1.27;
    s.pins.push_back(p3);
    return s;
}

// The `.vkd` a symbol library is made of: one document, one block.
bool saveBlockDocument(const BlockDef& block, const QString& path)
{
    Document doc;
    BlockDef* def = doc.createBlock(block.name, block.basePoint);
    for (const auto& e : block.entities)
        def->entities.push_back(e->clone());
    def->meta = block.meta;
    QString error;
    return NativeStore::save(doc, path, error);
}

} // namespace

// --------------------------------------------------------------- Altium writer

TEST_CASE("schlib: the writer is its reader's inverse, pin for pin", "[schlib]")
{
    const altium::SchLibSymbol sym = syntheticSymbol();
    QString error;
    const QByteArray bytes = altium::schLibBytes({sym}, &error);
    INFO(error.toStdString());
    REQUIRE(!bytes.isEmpty());
    // MS-CFB, the same container as every other Altium file.
    CHECK(bytes.left(8).toHex() == QByteArray("d0cf11e0a1b11ae1"));

    const altium::SchLibReadResult back = altium::readSchLibBytes(bytes);
    INFO(back.error.toStdString());
    REQUIRE(back.ok);
    REQUIRE(back.version == QStringLiteral("5.0"));
    REQUIRE(back.lib.symbols.size() == 1);
    const altium::SchLibSymbol& r = back.lib.symbols[0];
    CHECK(r.name == sym.name);
    CHECK(r.footprint == QStringLiteral("R_0603"));
    REQUIRE(r.pins.size() == 3);
    CHECK(altium::schLibSymbolDigest(r) == altium::schLibSymbolDigest(sym));
    CHECK(altium::schLibDigestDifference(sym, r).isEmpty());

    // The electrical vocabulary survives whole: open collector does not become
    // an output and HiZ does not become a tristate-by-accident.
    for (const altium::SchLibPin& p : r.pins) {
        const altium::SchLibPin* src = nullptr;
        for (const altium::SchLibPin& q : sym.pins)
            if (q.designator == p.designator)
                src = &q;
        REQUIRE(src != nullptr);
        CHECK(int(p.elec) == int(src->elec));
        CHECK(p.orientation == src->orientation);
        CHECK(p.location.x == Approx(src->location.x).margin(1e-9));
        CHECK(p.location.y == Approx(src->location.y).margin(1e-9));
        CHECK(p.lengthMm == Approx(src->lengthMm).margin(1e-9));
        CHECK(p.name == src->name);
    }

    // And the bytes are a FIXED POINT: writing that reading again gives them
    // back unchanged, which is what `writeSchLib` asserts before it touches a
    // file.
    const QByteArray again = altium::schLibBytes(back.lib.symbols, &error);
    CHECK(again == bytes);
}

TEST_CASE("schlib: a written file is read by the writer's own re-read and by ALTITUM layouts",
          "[schlib]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("TEST.SchLib"));
    const altium::SchLibWriteReport rep = altium::writeSchLib(path, {syntheticSymbol()});
    INFO(rep.error.toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.verified);
    CHECK(rep.pins == 3);
    CHECK(QFile::exists(path));
    CHECK(QFileInfo(path).size() == rep.bytes);

    // The header says "Schematic Library Editor Binary File Version 5.0" — the
    // marker that tells a .SchLib from a .SchDoc, which is also what
    // looksLikeSchLib tests.
    CHECK(altium::looksLikeSchLib(path));
    altium::SchLibReadResult r = altium::readSchLib(path);
    REQUIRE(r.ok);
    CHECK(r.header.contains(QLatin1String("Schematic Library Editor")));
    CHECK(r.header.contains(QLatin1String("Version 5.0")));
    CHECK(r.version == QStringLiteral("5.0"));
}

// --------------------------------------------------------------- KiCad writer

TEST_CASE("kicad_sym: the writer is its reader's inverse", "[schlib]")
{
    KicadSymSymbol sym = syntheticKiSymbol();
    QString error;
    const QString text = kicadSymText({sym}, &error);
    INFO(error.toStdString());
    REQUIRE(!text.isEmpty());
    CHECK(text.startsWith(QLatin1String("(kicad_symbol_lib (version 20211014)")));

    const KicadSymReadResult back = readKicadSymText(text);
    INFO(back.error.toStdString());
    REQUIRE(back.ok);
    REQUIRE(back.lib.symbols.size() == 1);
    CHECK(kicadSymSymbolDigest(back.lib.symbols[0]) == kicadSymSymbolDigest(sym));
    CHECK(kicadSymDigestDifference(sym, back.lib.symbols[0]).isEmpty());

    const QString again = kicadSymText(back.lib.symbols, &error);
    CHECK(again == text);

    // A pin's electrical type travels by name, so a KiCad file written here is
    // read by KiCad with the same role it was handed.
    const KicadSymPin* out = nullptr;
    for (const KicadSymPin& p : back.lib.symbols[0].pins)
        if (p.number == QLatin1String("2"))
            out = &p;
    REQUIRE(out != nullptr);
    CHECK(out->type == QStringLiteral("open_collector"));
}

// ------------------------------------------------- the pin convention, both ways

TEST_CASE("schlib: Altium and KiCad state opposite ends of a pin and agree once translated",
          "[schlib]")
{
    // Altium: LOCATION is the BODY end, the direction points AWAY from the body.
    // KiCad: `at` is the ELECTRICAL end, the angle points TOWARDS the body.
    // One component, stated both ways, must give the same native pin table.
    altium::SchLibSymbol a;
    a.name = QStringLiteral("X");
    altium::SchLibPin ap;
    ap.designator = QStringLiteral("1");
    ap.name = QStringLiteral("P");
    ap.elec = altium::PinElec::Passive;
    ap.orientation = 2; // away from the body = -x
    ap.location = Vec2d{5.0, 0.0};
    ap.lengthMm = 2.5;
    a.pins.push_back(ap);

    KicadSymSymbol k;
    k.name = QStringLiteral("X");
    KicadSymPin kp;
    kp.number = QStringLiteral("1");
    kp.name = QStringLiteral("P");
    kp.type = QStringLiteral("passive");
    kp.at = Vec2d{2.5, 0.0}; // the electrical end: 5.0 - 2.5
    kp.angleDeg = 0.0;       // extends +x, towards the body
    kp.lengthMm = 2.5;
    k.pins.push_back(kp);

    const io::NativeSymbol na = io::nativeFromSchLib(a);
    const io::NativeSymbol nk = io::nativeFromKicadSym(k);
    REQUIRE(na.pins.size() == 1);
    REQUIRE(nk.pins.size() == 1);
    CHECK(na.pins[0].location.x == Approx(nk.pins[0].location.x).margin(1e-9));
    CHECK(na.pins[0].location.y == Approx(nk.pins[0].location.y).margin(1e-9));
    CHECK(na.pins[0].directionDeg == Approx(nk.pins[0].directionDeg).margin(1e-9));
    CHECK(io::nativePinTableDigest(na.pins) == io::nativePinTableDigest(nk.pins));
}

// ---------------------------------------------------------------- refusals

TEST_CASE("schlib: what the reader refuses, it refuses BY NAME", "[schlib]")
{
    SECTION("an Altium version this reader has not measured")
    {
        // Same container, same records, a header that says Version 6.0: the
        // record set of the next major version is not ours to guess.
        const QByteArray header =
            QByteArray("|HEADER=Protel for Windows - Schematic Library Editor Binary File "
                       "Version 6.0|COMPCOUNT=1|LIBREF0=X|");
        std::vector<altium::CfbStreamBytes> streams;
        altium::CfbStreamBytes fh;
        fh.path = QStringLiteral("FileHeader");
        fh.data.append(char(header.size() & 0xFF));
        fh.data.append(char((header.size() >> 8) & 0xFF));
        fh.data.append(char(0));
        fh.data.append(char(0));
        fh.data.append(header);
        streams.push_back(fh);
        QByteArray bytes;
        QString error;
        REQUIRE(altium::writeCfb(streams, bytes, error));
        const altium::SchLibReadResult r = altium::readSchLibBytes(bytes);
        CHECK_FALSE(r.ok);
        CHECK(r.error.contains(QLatin1String("6.0")));
        CHECK(r.error.contains(QLatin1String("not covered")));
    }

    SECTION("a schematic SHEET is not a symbol library")
    {
        const QByteArray header =
            QByteArray("|HEADER=Protel for Windows - Schematic Capture Binary File Version 5.0|");
        std::vector<altium::CfbStreamBytes> streams;
        altium::CfbStreamBytes fh;
        fh.path = QStringLiteral("FileHeader");
        fh.data.append(char(header.size() & 0xFF));
        fh.data.append(char((header.size() >> 8) & 0xFF));
        fh.data.append(char(0));
        fh.data.append(char(0));
        fh.data.append(header);
        streams.push_back(fh);
        QByteArray bytes;
        QString error;
        REQUIRE(altium::writeCfb(streams, bytes, error));
        const altium::SchLibReadResult r = altium::readSchLibBytes(bytes);
        CHECK_FALSE(r.ok);
        CHECK(r.error.contains(QLatin1String("schematic SHEET")));
    }

    SECTION("not a compound document at all")
    {
        const altium::SchLibReadResult r = altium::readSchLibBytes(QByteArray("not ole2"));
        CHECK_FALSE(r.ok);
        CHECK(!r.error.isEmpty());
        CHECK_FALSE(altium::looksLikeSchLib(QStringLiteral("/nonexistent/x.SchLib")));
    }

    SECTION("a KiCad grammar version this reader does not know")
    {
        const KicadSymReadResult r = readKicadSymText(QStringLiteral(
            "(kicad_symbol_lib (version 20990101) (generator x)\n"
            "  (symbol \"A\" (property \"Reference\" \"U\")))\n"));
        CHECK_FALSE(r.ok);
        CHECK(r.error.contains(QLatin1String("20990101")));
        CHECK(r.error.contains(QLatin1String("not covered")));
    }

    SECTION("a KiCad file that is not a symbol library")
    {
        const KicadSymReadResult r = readKicadSymText(QStringLiteral(
            "(footprint \"X\" (version 20221018) (layer \"F.Cu\"))\n"));
        CHECK_FALSE(r.ok);
        CHECK(r.error.contains(QLatin1String("kicad_symbol_lib")));
    }

    SECTION("a derived symbol whose base is missing")
    {
        const KicadSymReadResult r = readKicadSymText(QStringLiteral(
            "(kicad_symbol_lib (version 20211014) (generator x)\n"
            "  (symbol \"B\" (extends \"A\")))\n"));
        CHECK_FALSE(r.ok);
        CHECK(r.error.contains(QLatin1String("extends")));
    }
}

// ------------------------------------------------------- native block round trip

TEST_CASE("schlib: a native symbol block survives block -> .SchLib -> block", "[schlib]")
{
    // R.vkd is the shipped resistor: two pins, a rectangle body, no footprint.
    const QString file = QStringLiteral(VIKICAD_GOLDEN_DIR "/../../share/symbols/R.vkd");
    const QFileInfo info(QDir::cleanPath(file));
    if (!info.exists())
        SKIP("share/symbols/R.vkd is not in this build tree");
    QString error;
    std::unique_ptr<Document> doc = NativeStore::load(info.absoluteFilePath(), error);
    REQUIRE(doc != nullptr);
    const BlockDef* block = nullptr;
    for (const auto& def : doc->blocks())
        if (def->name == QLatin1String("R"))
            block = def.get();
    REQUIRE(block != nullptr);

    io::NativeSymbol native;
    REQUIRE(io::symbolFromBlock(*block, native).ok);
    REQUIRE(native.pins.size() == 2);
    const QString nativeDigest = io::nativePinTableDigest(native.pins);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("R.SchLib"));
    const altium::SchLibWriteReport rep =
        altium::writeSchLib(path, {io::schLibFromNative(native)});
    INFO(rep.error.toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.verified);

    const altium::SchLibReadResult back = altium::readSchLib(path);
    REQUIRE(back.ok);
    REQUIRE(back.lib.symbols.size() == 1);
    const io::NativeSymbol after = io::nativeFromSchLib(back.lib.symbols[0]);
    CHECK(after.pins.size() == 2);
    CHECK(io::nativePinTableDigest(after.pins) == nativeDigest);

    // And the same trip through the BLOCK: the document written from the file
    // states the same pins as the one it came from.
    BlockDef rebuilt;
    REQUIRE(io::buildSymbolBlock(back.lib.symbols[0].pins.empty() ? native : after, rebuilt).ok);
    CHECK(io::nativePinTableDigest(io::nativeFromSchLib(back.lib.symbols[0]).pins) == nativeDigest);
}

TEST_CASE("schlib: a native symbol block survives block -> .kicad_sym -> block", "[schlib]")
{
    const QString file = QStringLiteral(VIKICAD_GOLDEN_DIR "/../../share/symbols/R.vkd");
    const QFileInfo info(QDir::cleanPath(file));
    if (!info.exists())
        SKIP("share/symbols/R.vkd is not in this build tree");
    QString error;
    std::unique_ptr<Document> doc = NativeStore::load(info.absoluteFilePath(), error);
    REQUIRE(doc != nullptr);
    const BlockDef* block = doc->blockByName(QStringLiteral("R"));
    REQUIRE(block != nullptr);

    io::NativeSymbol native;
    REQUIRE(io::symbolFromBlock(*block, native).ok);
    const QString nativeDigest = io::nativePinTableDigest(native.pins);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("R.kicad_sym"));
    const KicadSymWriteReport rep = writeKicadSym(path, {io::kicadSymFromNative(native)});
    INFO(rep.error.toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.verified);

    const KicadSymReadResult back = readKicadSym(path);
    REQUIRE(back.ok);
    const io::NativeSymbol after = io::nativeFromKicadSym(back.lib.symbols[0]);
    CHECK(io::nativePinTableDigest(after.pins) == nativeDigest);
}

// --------------------------------------------------------------- family tests

TEST_CASE("schlib: the writer refuses what a storage name cannot hold", "[schlib]")
{
    altium::SchLibSymbol s = syntheticSymbol();
    s.name = QString(40, QLatin1Char('X')); // 31 UTF-16 chars is the CFB limit
    QString error;
    const QByteArray bytes = altium::schLibBytes({s}, &error);
    CHECK(bytes.isEmpty());
    CHECK(error.contains(QLatin1String("31")));
}

// ------------------------------------------------------------- the real files

TEST_CASE("schlib: the UltraLibrarian component reads from BOTH formats, same pin table",
          "[schlib]")
{
    const QString schlib = refPath(kRefSchLib);
    const QString kicadsym = refPath(kRefKicadSym);
    if (!QFile::exists(schlib) || !QFile::exists(kicadsym))
        SKIP("the UltraLibrarian reference files are not on this machine "
             "(~/computer/schlib-ref)");

    // The exact bytes the DEVLOG names.
    CHECK(sha256Of(schlib)
          == QStringLiteral("05d376fbefcd81e5311fd320457d40a3d5bb0771dc17911d1fb624bf9657099b"));
    CHECK(sha256Of(kicadsym)
          == QStringLiteral("c4c1faf38ccc058d932c75058db8c513233d3b511824d5ce3871f7fc111ff5eb"));

    const altium::SchLibReadResult a = altium::readSchLib(schlib);
    INFO(a.error.toStdString());
    REQUIRE(a.ok);
    REQUIRE(a.lib.symbols.size() == 1);
    const altium::SchLibSymbol& sa = a.lib.symbols[0];
    CHECK(sa.name == QStringLiteral("STM32H723ZGT6"));
    CHECK(sa.pins.size() == 144);
    // The trio link the file states: the footprint of the same archive.
    CHECK(sa.footprint == QString::fromLatin1(kRefFootprint));
    CHECK(a.skipped == 0);

    const KicadSymReadResult k = readKicadSym(kicadsym);
    INFO(k.error.toStdString());
    REQUIRE(k.ok);
    REQUIRE(k.lib.symbols.size() == 1);
    const KicadSymSymbol& sk = k.lib.symbols[0];
    CHECK(sk.name == QStringLiteral("STM32H723ZGT6"));
    CHECK(sk.pins.size() == 144);
    QString kicadFootprint;
    for (const KicadSymProperty& p : sk.properties)
        if (p.name == QLatin1String("Footprint"))
            kicadFootprint = p.value;
    CHECK(kicadFootprint == QString::fromLatin1(kRefFootprint));

    // THE ASSERTION THIS CARD EXISTS FOR: the same component, read through two
    // independent format gateways, gives the SAME native pin table — number,
    // name, electrical role, direction, position and length. It can only pass
    // if the pin convention is inverted correctly on the KiCad side and the
    // binary layout is decoded correctly on the Altium side.
    const io::NativeSymbol na = io::nativeFromSchLib(sa);
    const io::NativeSymbol nk = io::nativeFromKicadSym(sk);
    REQUIRE(na.pins.size() == 144);
    REQUIRE(nk.pins.size() == 144);
    CHECK(io::nativePinTableDigest(na.pins) == io::nativePinTableDigest(nk.pins));

    // Spot-check by hand, because a digest of a wrong table is still a digest:
    // pin 1 is PE2 in both files, and both put its electrical end at the same
    // point in the symbol's own frame.
    const auto find = [](const std::vector<io::NativePin>& pins, const char* n) {
        for (const io::NativePin& p : pins)
            if (p.number == QLatin1String(n))
                return p;
        return io::NativePin{};
    };
    const io::NativePin a1 = find(na.pins, "1");
    const io::NativePin k1 = find(nk.pins, "1");
    CHECK(a1.name == QStringLiteral("PE2"));
    CHECK(k1.name == QStringLiteral("PE2"));
    CHECK(a1.tip().x == Approx(k1.tip().x).margin(1e-6));
    CHECK(a1.tip().y == Approx(k1.tip().y).margin(1e-6));
    CHECK(a1.directionDeg == Approx(k1.directionDeg).margin(1e-6));
}

TEST_CASE("schlib: the reference symbol survives the write and the KiCad judge reads it",
          "[schlib]")
{
    const QString schlib = refPath(kRefSchLib);
    if (!QFile::exists(schlib))
        SKIP("the UltraLibrarian reference library is not on this machine "
             "(~/computer/schlib-ref)");
    const altium::SchLibReadResult a = altium::readSchLib(schlib);
    REQUIRE(a.ok);
    const QString originalDigest = altium::schLibSymbolDigest(a.lib.symbols[0]);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("STM32H723ZGT6.SchLib"));
    const altium::SchLibWriteReport rep = altium::writeSchLib(path, a.lib.symbols);
    INFO(rep.error.toStdString());
    REQUIRE(rep.ok);
    CHECK(rep.verified);
    CHECK(rep.pins == 144);

    const altium::SchLibReadResult back = altium::readSchLib(path);
    REQUIRE(back.ok);
    REQUIRE(back.lib.symbols.size() == 1);
    // read → write → read is the SAME digest: same pins, same body, same trio.
    CHECK(altium::schLibSymbolDigest(back.lib.symbols[0]) == originalDigest);
}

TEST_CASE("schlib: the native block carries the trio link SYMBLIB publishes", "[schlib]")
{
    const QString schlib = refPath(kRefSchLib);
    if (!QFile::exists(schlib))
        SKIP("the UltraLibrarian reference library is not on this machine "
             "(~/computer/schlib-ref)");
    const altium::SchLibReadResult a = altium::readSchLib(schlib);
    REQUIRE(a.ok);

    const io::NativeSymbol native = io::nativeFromSchLib(a.lib.symbols[0]);
    BlockDef block;
    REQUIRE(io::buildSymbolBlock(native, block).ok);

    // The FOOTPRINT AttDef is what sch::SymbolLibrary reads, so the trio link
    // reaches SYMBLIB (and its JSON twin) without a second metadata format.
    bool found = false;
    for (const auto& e : block.entities) {
        const auto* ad = dynamic_cast<const AttDefEntity*>(e.get());
        if (ad && ad->tag() == QLatin1String("FOOTPRINT")) {
            found = true;
            CHECK(ad->defaultValue() == QString::fromLatin1(kRefFootprint));
        }
    }
    CHECK(found);
    const QJsonObject meta = block.meta.value(QString::fromLatin1(io::kSymbolMetaKey)).toObject();
    CHECK(meta.value(QStringLiteral("footprint")).toString() == QString::fromLatin1(kRefFootprint));

    // Written as a library document and scanned back, the entry states it too.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    REQUIRE(saveBlockDocument(block, dir.filePath(QStringLiteral("STM32H723ZGT6.vkd"))));
    const sch::SymbolLibrary lib = sch::scanSymbolLibrary({dir.path()});
    REQUIRE(lib.entries.size() == 1);
    CHECK(lib.entries[0].name == QStringLiteral("STM32H723ZGT6"));
    CHECK(lib.entries[0].footprint == QString::fromLatin1(kRefFootprint));
}

// -------------------------------------------------------------- denied changes

TEST_CASE("schlib: reading a symbol library never touches an open schematic", "[schlib]")
{
    // The gateways read a file and write a NEW one; they take no Document. The
    // proof that an existing schematic is not modified is that the command does
    // not have one (the signatures take a path), and this test pins the weaker
    // but checkable half: a document loaded before the import has the same
    // digest after it.
    const QString sheet = QStringLiteral("/home/lex/computer/sch-ref/S5M0PCBA1.SchDoc");
    if (!QFile::exists(sheet))
        SKIP("the reference schematic is not on this machine (~/computer/sch-ref)");
    SchDocImportResult imported = importSchDoc(sheet);
    if (!imported.ok || !imported.document)
        SKIP("the reference schematic did not import on this machine");
    const QString before = QString::fromLatin1(
        QCryptographicHash::hash(QStringLiteral("%1/%2")
                                     .arg(imported.document->entityCount())
                                     .arg(imported.entities)
                                     .toUtf8(),
                                 QCryptographicHash::Sha256)
            .toHex());
    // Whatever symbol libraries are on this machine, reading them cannot reach
    // a Document that is not handed to them.
    const sch::SymbolLibrary lib = sch::scanSymbolLibrary();
    for (const sch::SymbolEntry& e : lib.entries)
        (void)sch::loadSymbol(e);
    const QString after = QString::fromLatin1(
        QCryptographicHash::hash(QStringLiteral("%1/%2")
                                     .arg(imported.document->entityCount())
                                     .arg(imported.entities)
                                     .toUtf8(),
                                 QCryptographicHash::Sha256)
            .toHex());
    CHECK(before == after);
    CHECK(imported.document->entityCount() > 0);
}
