#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <cstring>

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <zlib.h>

#include "io/altium/CfbWriter.h"
#include "io/altium/PcbLibIo.h"

// IO-PCBLIB — the Altium footprint library reader (.PcbLib and .IntLib).
//
// Two fixtures, the same split the .PcbDoc writer's tests use:
//   * a SYNTHETIC library built here with our own CfbWriter — one footprint,
//     four pads at stated positions and sizes, one track — so the case runs
//     everywhere and pins the container, the record framing, the Parameters
//     stream and the anchor;
//   * a SECOND generated fixture (`QUAD-TEST`, card `t_c96a1e1b`) whose numbers
//     are invented, pairwise distinct and deliberately off-centre: it is what
//     the reader is judged on for GEOMETRY — sizes, relative positions, shape,
//     anchor — rather than on a name;
//   * the same synthetic .PcbLib wrapped as an .IntLib (one prefix byte + zlib),
//     which is the .IntLib path proven without shipping anyone's bytes;
//   * the REAL LDL1117S50R_.IntLib of the card, SKIPPED when the vault mount is
//     absent, which is the card's acceptance case: footprint
//     SOT230P700X180-4N with four pads and its full geometry.
//
// What the assertions are made of: the pad COUNT, every pad's designator, its
// size in millimetres and its position in the footprint's own frame (that is
// what "comparable geometry, not just a name" means for the ECO that will place
// this part), the drawn contour per layer, and the anchor.

using namespace viki;

namespace {

qint32 units(double mm) { return qint32(std::llround(mm / (0.0254 * 1e-4))); }

void put32(QByteArray& d, int v)
{
    for (int i = 0; i < 4; ++i)
        d.append(char((v >> (8 * i)) & 0xFF));
}

// The frame every Altium property record uses: u32 length, then the ASCII text.
QByteArray propRecord(const char* body)
{
    QByteArray out;
    put32(out, int(std::strlen(body)));
    out.append(body);
    return out;
}

// Sub-record 5 of a pad: the drawn geometry, at the offsets io/PcbDocIo.cpp
// decodes (layer 0, position 13, sizes 21/29/37, hole 45, shapes 49-51,
// rotation 52, plated 60, pad mode 62). 110 bytes = the short form, so the
// hole-rotation field is absent and the reader must answer 0 for it.
QByteArray padSub5(int layer, Vec2d pos, Vec2d size, int shape)
{
    QByteArray s(110, '\0');
    const auto w8 = [&s](int at, int v) { s[at] = char(v & 0xFF); };
    const auto w16 = [&s](int at, int v) {
        s[at] = char(v & 0xFF);
        s[at + 1] = char((v >> 8) & 0xFF);
    };
    const auto w32 = [&s](int at, int v) {
        for (int i = 0; i < 4; ++i)
            s[at + i] = char((v >> (8 * i)) & 0xFF);
    };
    w8(0, layer);
    w16(3, 0xFFFF);  // no net: a library pad is on none
    w16(5, 0xFFFF);  // no polygon
    w16(7, 0xFFFF);  // no component
    w32(13, units(pos.x));
    w32(17, units(pos.y));
    w32(21, units(size.x));
    w32(25, units(size.y));
    w32(29, units(size.x));
    w32(33, units(size.y));
    w32(37, units(size.x));
    w32(41, units(size.y));
    w32(45, 0);     // no hole
    w8(49, shape);
    w8(50, shape);
    w8(51, shape);
    char rot[8] = {0};
    std::memcpy(s.data() + 52, rot, 8);
    w8(60, 1);      // plated (the file's flag; the reader keeps it)
    w8(62, 0);      // simple pad
    return s;
}

// One pad record: type byte 2, then SIX length-prefixed sub-records.
QByteArray padRecord(const char* designator, Vec2d pos, Vec2d size, int layer = 1,
                     int shape = 1)
{
    QByteArray out;
    out.append(char(2));
    // sub-record 1: the designator, u8 length + characters.
    QByteArray name;
    name.append(char(std::strlen(designator)));
    name.append(designator);
    put32(out, name.size());
    out += name;
    for (int i = 0; i < 3; ++i) { // sub-records 2, 3, 4: empty in this fixture
        put32(out, 0);
    }
    const QByteArray sub5 = padSub5(layer, pos, size, shape);
    put32(out, sub5.size());
    out += sub5;
    put32(out, 0); // sub-record 6: the per-layer table, absent here
    return out;
}

// One track record: type byte 4, one sub-record (layer, net at 3, ends 13/21,
// width 29).
QByteArray trackRecord(int layer, Vec2d a, Vec2d b, double widthMm)
{
    QByteArray sub(36, '\0');
    sub[0] = char(layer);
    const auto w16 = [&sub](int at, int v) {
        sub[at] = char(v & 0xFF);
        sub[at + 1] = char((v >> 8) & 0xFF);
    };
    const auto w32 = [&sub](int at, int v) {
        for (int i = 0; i < 4; ++i)
            sub[at + i] = char((v >> (8 * i)) & 0xFF);
    };
    w16(3, 0xFFFF);
    w32(13, units(a.x));
    w32(17, units(a.y));
    w32(21, units(b.x));
    w32(25, units(b.y));
    w32(29, units(widthMm));
    QByteArray out;
    out.append(char(4));
    put32(out, sub.size());
    out += sub;
    return out;
}

// A complete, minimal .PcbLib: one footprint, four pads (the shape of the
// measured SOT-23-4: three on one side, one wide tab), one silkscreen track.
QByteArray syntheticLib()
{
    const QString fp = QStringLiteral("SOT-TEST");
    QByteArray data;
    // The leading record: u32 length, type 0x11, then the footprint name.
    QByteArray nameRec;
    nameRec.append(char(0x11));
    nameRec.append(fp.toLatin1());
    put32(data, nameRec.size());
    data += nameRec;
    data += padRecord("1", Vec2d{-3.015, 2.300}, Vec2d{1.98, 0.93});
    data += padRecord("2", Vec2d{-3.015, 0.000}, Vec2d{1.98, 0.93});
    data += padRecord("3", Vec2d{-3.015, -2.300}, Vec2d{1.98, 0.93});
    data += padRecord("4", Vec2d{3.015, 0.000}, Vec2d{1.98, 3.23});
    data += trackRecord(33, Vec2d{-1.75, -3.25}, Vec2d{1.75, -3.25}, 0.127);

    QByteArray header;
    put32(header, 5); // the record count, the name record excluded

    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeader"),
                       QByteArray("PCB 6.0 Binary Library File")});
    streams.push_back({QStringLiteral("Library/Header"), QByteArray(4, '\0')});
    streams.push_back({QStringLiteral("Library/Data"),
                       propRecord("|KIND=Protel_Advanced_PCB_Library|VERSION=3.00|"
                                  "V9_MASTERSTACK_NAME=Master layer stack")});
    streams.push_back({QStringLiteral("Library/EmbeddedFonts"), QByteArray(4, '\0')});
    streams.push_back({fp + QStringLiteral("/Header"), header});
    streams.push_back({fp + QStringLiteral("/Data"), data});
    streams.push_back({fp + QStringLiteral("/Parameters"),
                       propRecord("|PATTERN=SOT-TEST|HEIGHT=1.8mm|DESCRIPTION=fixture")});
    QByteArray out;
    QString error;
    REQUIRE(altium::writeCfb(streams, out, error));
    return out;
}

// The card's own fixture (t_c96a1e1b): a .PcbLib WRITTEN BY OUR CfbWriter, with
// four pads of KNOWN sizes and positions, so the reader is judged on GEOMETRY
// and not on a name. Every number below is invented for this test and every one
// is a multiple of 25 mil (0.635 mm), which the file's 1/10 000 mil integers
// hold exactly — nothing here is copied from a vendor library, and no vendor
// byte is committed: the fixture is GENERATED at run time, never stored.
//
// The pattern is deliberately ASYMMETRIC and OFF-CENTRE: its centroid is
// (5.08, 3.81), not the origin, so a reader that "found" the anchor as the
// centre of the pads, or that re-based the positions on the bounding box, would
// answer something other than what the file states.
struct PadExpect {
    const char* designator;
    double x, y, sx, sy;
    int shape; // 1 = circle (an oval when the two sides differ), 2 = rect
};

const PadExpect kQuadPads[4] = {
    {"1", 2.540, 6.350, 2.540, 1.270, 2},
    {"2", 7.620, 6.350, 1.905, 0.635, 1},
    {"3", 7.620, 1.270, 1.270, 2.540, 2},
    {"4", 2.540, 1.270, 3.810, 2.540, 1},
};

QByteArray syntheticQuadLib()
{
    const QString fp = QStringLiteral("QUAD-TEST");
    QByteArray data;
    QByteArray nameRec;
    nameRec.append(char(0x11));
    nameRec.append(fp.toLatin1());
    put32(data, nameRec.size());
    data += nameRec;
    for (const PadExpect& e : kQuadPads)
        data += padRecord(e.designator, Vec2d{e.x, e.y}, Vec2d{e.sx, e.sy}, 1, e.shape);

    QByteArray header;
    put32(header, 4); // the record count, the name record excluded

    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeader"),
                       QByteArray("PCB 6.0 Binary Library File")});
    streams.push_back({QStringLiteral("Library/Header"), QByteArray(4, '\0')});
    streams.push_back({QStringLiteral("Library/Data"),
                       propRecord("|KIND=Protel_Advanced_PCB_Library|VERSION=3.00|")});
    streams.push_back({fp + QStringLiteral("/Header"), header});
    streams.push_back({fp + QStringLiteral("/Data"), data});
    streams.push_back({fp + QStringLiteral("/Parameters"),
                       propRecord("|PATTERN=QUAD-TEST|HEIGHT=0.635mm|DESCRIPTION=fixture|")});
    QByteArray out;
    QString error;
    REQUIRE(altium::writeCfb(streams, out, error));
    return out;
}

QByteArray deflateBytes(const QByteArray& in)
{
    uLongf cap = compressBound(uLong(in.size()));
    QByteArray out(int(cap), '\0');
    if (compress2(reinterpret_cast<Bytef*>(out.data()), &cap,
                  reinterpret_cast<const Bytef*>(in.constData()), uLong(in.size()),
                  Z_BEST_COMPRESSION)
        != Z_OK)
        return QByteArray();
    out.resize(int(cap));
    return out;
}

// The same library the way an .IntLib carries it: a PCBLib storage whose
// `.pcblib` stream is one prefix byte (0x02, what the real file has) followed by
// the zlib stream that inflates to the CFB above.
QByteArray syntheticIntLib(const QByteArray& pcblib)
{
    QByteArray packed;
    packed.append(char(0x02));
    packed += deflateBytes(pcblib);
    REQUIRE(!packed.isEmpty());
    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("PCBLib/0.pcblib"), packed});
    streams.push_back({QStringLiteral("Version.Txt"), QByteArray("9.0.0")});
    QByteArray out;
    QString error;
    REQUIRE(altium::writeCfb(streams, out, error));
    return out;
}

// The real file the card names. Present on BigB (vault mount), absent elsewhere.
const char* kRealIntLib =
    "/mnt/ssd120/LSB/_3_Ressources/25-PCB_Desing/Library_and_schematic/ALTIUM/"
    "Composantes_Telecharges/LDL1117S50R_.IntLib";

} // namespace

TEST_CASE("PcbLib: a synthetic library reads back as the footprint it states", "[pcblib]")
{
    const PcbLibLibrary lib = readPcbLibBytes(syntheticLib(), QStringLiteral("synthetic"));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    REQUIRE(lib.stats.footprints == 1);
    CHECK(lib.names() == QStringList{QStringLiteral("SOT-TEST")});

    const PcbLibFootprint* fp = lib.find(QStringLiteral("SOT-TEST"));
    REQUIRE(fp != nullptr);
    // The anchor is the library origin: the frame every primitive is stated in.
    CHECK(fp->anchor.x == 0.0);
    CHECK(fp->anchor.y == 0.0);
    CHECK(fp->padCount() == 4);
    CHECK(fp->tracks.size() == 1);
    CHECK(fp->arcs.empty());
    CHECK(fp->statedPattern == QStringLiteral("SOT-TEST"));
    CHECK(fp->heightMm == Catch::Approx(1.8).margin(1e-9));

    // Pad by pad: designator, size, position. The tolerance is one Altium unit
    // (2.54e-6 mm): the file states integers of 1/10 000 mil.
    const double tol = 2.6e-6;
    CHECK(fp->pads.at(0).designator == QStringLiteral("1"));
    CHECK(fp->pads.at(0).position.x == Catch::Approx(-3.015).margin(tol));
    CHECK(fp->pads.at(0).position.y == Catch::Approx(2.300).margin(tol));
    CHECK(fp->pads.at(0).topSize.x == Catch::Approx(1.98).margin(tol));
    CHECK(fp->pads.at(0).topSize.y == Catch::Approx(0.93).margin(tol));
    CHECK(fp->pads.at(0).isOval()); // circle code 1 with unequal sides = stadium
    CHECK(fp->pads.at(0).layer == 1);
    CHECK(fp->pads.at(0).holeSize == 0.0); // surface mount

    CHECK(fp->pads.at(3).designator == QStringLiteral("4"));
    CHECK(fp->pads.at(3).position.x == Catch::Approx(3.015).margin(tol));
    CHECK(fp->pads.at(3).position.y == Catch::Approx(0.0).margin(tol));
    CHECK(fp->pads.at(3).topSize.y == Catch::Approx(3.23).margin(tol));

    // The drawn contour: layer and width come from the record, not from a guess.
    CHECK(fp->tracks.at(0).layer == 33);
    CHECK(fp->tracks.at(0).width == Catch::Approx(0.127).margin(tol));
    CHECK(fp->tracks.at(0).start.x == Catch::Approx(-1.75).margin(tol));

    // Pad bounding box, in the footprint's frame: what a placement check reads.
    Vec2d lo, hi;
    REQUIRE(fp->padBounds(lo, hi));
    CHECK(lo.x == Catch::Approx(-4.005).margin(tol));
    CHECK(lo.y == Catch::Approx(-2.765).margin(tol));
    CHECK(hi.x == Catch::Approx(4.005).margin(tol));
    CHECK(hi.y == Catch::Approx(2.765).margin(tol));

    // A stream that ends exactly on its last byte is the proof the framing is
    // right: no warning may say otherwise.
    for (const QString& w : lib.warnings)
        CHECK(w.toStdString().find("does not land") == std::string::npos);

    // The two derived fields say "no" instead of inventing a value: this fixture
    // draws nothing on the courtyard layer and carries no 3D body.
    Vec2d cLo, cHi;
    CHECK_FALSE(fp->courtyard(cLo, cHi));
    CHECK(fp->models.empty());
    CHECK(fp->referenceLayer() == 1);
}

// THE FIXTURE CARD'S CASE (t_c96a1e1b). The library above is built by our own
// CfbWriter at run time and never stored, so the case is reproducible on any
// machine with no proprietary file at hand — and it asserts the READ GEOMETRY
// pad by pad against the values the fixture was written with: designators,
// sizes, RELATIVE positions and the anchor. A name-only test would pass on a
// reader that answered four empty pads.
TEST_CASE("PcbLib: the generated fixture reads back pad for pad, relative positions included",
          "[pcblib]")
{
    const QByteArray bytes = syntheticQuadLib();
    // REPRODUCIBLE: two runs of the writer hand back the same bytes, so nothing
    // in this case depends on a checked-in binary.
    CHECK(bytes == syntheticQuadLib());
    const char cfbMagic[4] = {char(0xD0), char(0xCF), char(0x11), char(0xE0)};
    CHECK(bytes.startsWith(QByteArray(cfbMagic, 4)));

    const PcbLibLibrary lib = readPcbLibBytes(bytes, QStringLiteral("fixture.PcbLib"));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    REQUIRE(lib.stats.footprints == 1);
    CHECK(lib.names() == QStringList{QStringLiteral("QUAD-TEST")});
    // Looked up case-insensitively, the way Altium and the ECO pair a pattern.
    const PcbLibFootprint* fp = lib.find(QStringLiteral("Quad-Test"));
    REQUIRE(fp != nullptr);
    CHECK(fp->statedPattern == QStringLiteral("QUAD-TEST"));
    CHECK(fp->heightMm == Catch::Approx(0.635).margin(1e-9));
    CHECK(fp->tracks.empty());
    CHECK(fp->arcs.empty());
    CHECK(fp->models.empty());
    REQUIRE(fp->padCount() == 4);

    const double tol = 2.6e-6; // one Altium unit of 1/10 000 mil
    const auto padBy = [fp](const char* name) -> const PcbLibPad* {
        for (const PcbLibPad& p : fp->pads)
            if (p.designator == QString::fromLatin1(name))
                return &p;
        return nullptr;
    };

    // Pad by pad: designator, size, position, shape, layer — named by designator,
    // never by index (a library's record order is not a contract).
    for (const PadExpect& e : kQuadPads) {
        INFO("pad " << e.designator);
        const PcbLibPad* p = padBy(e.designator);
        REQUIRE(p != nullptr);
        CHECK(p->position.x == Catch::Approx(e.x).margin(tol));
        CHECK(p->position.y == Catch::Approx(e.y).margin(tol));
        CHECK(p->topSize.x == Catch::Approx(e.sx).margin(tol));
        CHECK(p->topSize.y == Catch::Approx(e.sy).margin(tol));
        // The three drawn stacks agree in this fixture: a reader that mixed up
        // the top/mid/bottom offsets would disagree here.
        CHECK(p->midSize.x == Catch::Approx(e.sx).margin(tol));
        CHECK(p->botSize.y == Catch::Approx(e.sy).margin(tol));
        CHECK(p->shape == e.shape);
        CHECK(p->isOval() == (e.shape == 1 && std::abs(e.sx - e.sy) > 1e-9));
        CHECK(p->layer == 1);
        CHECK(p->holeSize == 0.0); // surface mount
    }

    // RELATIVE POSITIONS — the form the ECO compares, and the one a wrong frame
    // breaks even when every absolute value happens to look plausible.
    const PcbLibPad* p1 = padBy("1");
    const PcbLibPad* p2 = padBy("2");
    const PcbLibPad* p3 = padBy("3");
    const PcbLibPad* p4 = padBy("4");
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);
    REQUIRE(p3 != nullptr);
    REQUIRE(p4 != nullptr);
    CHECK(p2->position.x - p1->position.x == Catch::Approx(5.08).margin(tol)); // column pitch
    CHECK(p3->position.y - p4->position.y == Catch::Approx(0.0).margin(tol));  // same row
    CHECK(p1->position.y - p4->position.y == Catch::Approx(5.08).margin(tol)); // row pitch
    CHECK(p3->position.x == Catch::Approx(p2->position.x).margin(tol));        // same column
    // Sizes are pairwise distinct in this fixture, so a size read from the wrong
    // record cannot pass by coincidence; the tab (pad 4) is the widest.
    CHECK(p1->topSize.x - p2->topSize.x == Catch::Approx(0.635).margin(tol));
    CHECK(p4->topSize.x - p1->topSize.x == Catch::Approx(1.27).margin(tol));

    // ANCHORING. The anchor is the library origin — the frame every primitive is
    // stated in — and this fixture puts the pads' centre at (5.08, 3.81), not at
    // the origin, so an anchor "found" as a centroid or a bounding-box centre is
    // caught here instead of being silently right on a symmetric pattern.
    CHECK(fp->anchor.x == 0.0);
    CHECK(fp->anchor.y == 0.0);
    double cx = 0.0, cy = 0.0;
    for (const PcbLibPad& p : fp->pads) {
        cx += p.position.x;
        cy += p.position.y;
    }
    cx /= double(fp->pads.size());
    cy /= double(fp->pads.size());
    CHECK(cx == Catch::Approx(5.08).margin(tol));
    CHECK(cy == Catch::Approx(3.81).margin(tol));

    // The pad extent the placement check reads, in the same anchor frame.
    Vec2d lo, hi;
    REQUIRE(fp->padBounds(lo, hi));
    CHECK(lo.x == Catch::Approx(0.635).margin(tol));
    CHECK(lo.y == Catch::Approx(0.0).margin(tol));
    CHECK(hi.x == Catch::Approx(8.5725).margin(tol));
    CHECK(hi.y == Catch::Approx(6.985).margin(tol));

    // A stream walked to its exact end and a Header that agrees with the walk:
    // no framing warning may be raised on a fixture this test wrote itself.
    CHECK(lib.warnings.isEmpty());
}

TEST_CASE("PcbLib: an .IntLib is one prefix byte plus zlib in front of the same library",
          "[pcblib]")
{
    const QByteArray pcblib = syntheticLib();
    const PcbLibLibrary lib =
        readPcbLibBytes(syntheticIntLib(pcblib), QStringLiteral("synthetic.intlib"));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    CHECK(lib.stats.inflatedStreams == 1);
    CHECK(lib.stats.inflatedBytes == pcblib.size());
    CHECK(lib.stats.compressedBytes > 0);
    CHECK(lib.stats.footprints == 1);
    const PcbLibFootprint* fp = lib.find(QStringLiteral("SOT-TEST"));
    REQUIRE(fp != nullptr);
    CHECK(fp->padCount() == 4);
    CHECK(fp->pads.at(2).position.y == Catch::Approx(-2.300).margin(2.6e-6));
}

TEST_CASE("PcbLib: a board is refused by name, not read as a library", "[pcblib]")
{
    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeaderSix"), QByteArray("PCB 6.0 Binary File")});
    streams.push_back({QStringLiteral("Nets6/Data"), propRecord("|NAME=GND")});
    streams.push_back({QStringLiteral("Pads6/Data"), QByteArray()});
    QByteArray bytes;
    QString error;
    REQUIRE(altium::writeCfb(streams, bytes, error));

    const PcbLibLibrary lib = readPcbLibBytes(bytes, QStringLiteral("board.pcbdoc"));
    CHECK_FALSE(lib.ok);
    CHECK(lib.error.contains(QStringLiteral("BOARD")));
}

TEST_CASE("PcbLib: looksLikePcbLib accepts a library file and refuses a board file", "[pcblib]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString libPath = dir.filePath(QStringLiteral("test.PcbLib"));
    const QString intPath = dir.filePath(QStringLiteral("test.IntLib"));
    {
        QFile f(libPath);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(syntheticLib());
    }
    {
        QFile f(intPath);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(syntheticIntLib(syntheticLib()));
    }
    CHECK(looksLikePcbLib(libPath));
    CHECK(looksLikePcbLib(intPath));

    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeaderSix"), QByteArray("PCB 6.0 Binary File")});
    streams.push_back({QStringLiteral("Nets6/Data"), propRecord("|NAME=GND")});
    QByteArray board;
    QString error;
    REQUIRE(altium::writeCfb(streams, board, error));
    const QString boardPath = dir.filePath(QStringLiteral("board.PcbDoc"));
    {
        QFile f(boardPath);
        REQUIRE(f.open(QIODevice::WriteOnly));
        f.write(board);
    }
    CHECK_FALSE(looksLikePcbLib(boardPath));

    // The file path and the byte path agree on the same bytes.
    const PcbLibLibrary fromFile = readPcbLib(libPath);
    REQUIRE(fromFile.ok);
    CHECK(fromFile.names() == QStringList{QStringLiteral("SOT-TEST")});
}

// THE CARD'S ACCEPTANCE CASE. LDL1117S50R_.IntLib is a real Altium integrated
// library (BigB's vault mount): `PCBLib/0.pcblib` = 0x02 + zlib -> 134 144 bytes
// of CFB holding one footprint. The numbers asserted below were read out of the
// file by this reader and cross-checked against KiCad 9's ALTIUM parser layout
// (altium_parser_pcb.h / altium_pcb.cpp ParseFootprint); they are the file's own
// geometry, not a copy of a vendor's netlist.
TEST_CASE("PcbLib: the real SOT230P700X180-4N library answers with its full geometry",
          "[pcblib][ref]")
{
    if (!QFile::exists(QString::fromLatin1(kRealIntLib)))
        SKIP("LDL1117S50R_.IntLib is not on this machine (vault mount absent)");

    const PcbLibLibrary lib = readPcbLib(QString::fromLatin1(kRealIntLib));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    CHECK(lib.stats.inflatedStreams == 1);
    CHECK(lib.stats.inflatedBytes == 134144); // the inflated .PcbLib, measured
    CHECK(lib.names() == QStringList{QStringLiteral("SOT230P700X180-4N")});

    const PcbLibFootprint* fp = lib.find(QStringLiteral("SOT230P700X180-4N"));
    REQUIRE(fp != nullptr);
    CHECK(fp->anchor.x == 0.0);
    CHECK(fp->anchor.y == 0.0);
    CHECK(fp->statedPattern == QStringLiteral("SOT230P700X180-4N"));
    CHECK(fp->heightMm == Catch::Approx(1.8).margin(0.01)); // HEIGHT=70.8661mil

    // 4 pads: three 1.98 x 0.93 mm on the left column (pitch 2.3 mm) and the
    // 1.98 x 3.23 mm tab on the right. The file stores them in the order
    // 4, 3, 2, 1 (measured) — a library's record order is not a contract, so the
    // assertions name the designator instead of an index.
    REQUIRE(fp->padCount() == 4);
    const double tol = 2.6e-5; // one Altium unit is 2.54e-6 mm; keep a decade
    const auto padBy = [fp](const char* name) -> const PcbLibPad* {
        for (const PcbLibPad& p : fp->pads)
            if (p.designator == QString::fromLatin1(name))
                return &p;
        return nullptr;
    };
    struct Expect {
        const char* designator;
        double x, y, sx, sy;
    };
    const Expect expected[4] = {
        {"1", -3.015, 2.300, 1.98, 0.93},
        {"2", -3.015, 0.000, 1.98, 0.93},
        {"3", -3.015, -2.300, 1.98, 0.93},
        {"4", 3.015, 0.000, 1.98, 3.23},
    };
    for (const Expect& e : expected) {
        const PcbLibPad* p = padBy(e.designator);
        REQUIRE(p != nullptr);
        CHECK(p->position.x == Catch::Approx(e.x).margin(tol));
        CHECK(p->position.y == Catch::Approx(e.y).margin(tol));
        CHECK(p->topSize.x == Catch::Approx(e.sx).margin(tol));
        CHECK(p->topSize.y == Catch::Approx(e.sy).margin(tol));
        CHECK(p->layer == 1);
        CHECK(p->shape == 1);
        CHECK(p->holeSize == 0.0); // SMD
        CHECK(p->isOval());
    }

    // The contour: 14 tracks (silkscreen 33, component body 69, courtyard 71)
    // and the two pin-1 marker circles of radius 0.1 mm on layers 33 and 69.
    CHECK(fp->tracks.size() == 14);
    CHECK(fp->arcs.size() == 2);
    // One 3D body: the file states it as a NAME + a GUID (never geometry), and
    // the embedded STEP travels as a zlib stream beside the model table.
    REQUIRE(fp->models.size() == 1);
    CHECK(fp->models.at(0).name == QStringLiteral("step_temp.STEP"));
    CHECK(fp->models.at(0).id == QStringLiteral("{AF933E17-8434-4133-986E-4CE5B52924AA}"));
    CHECK(fp->models.at(0).embedded);
    CHECK(fp->models.at(0).rotX == Catch::Approx(90.0).margin(1e-3));
    CHECK(fp->models.at(0).streamPath == QStringLiteral("Library/Models/0"));
    CHECK(fp->models.at(0).streamBytes > 1000);
    CHECK(fp->models.at(0).streamCompressed);
    CHECK(fp->regions.empty());
    CHECK(fp->fills.empty());

    // The copper side is DERIVED (the format states no per-footprint layer):
    // every pad of this footprint is drawn on layer 1.
    CHECK(fp->referenceLayer() == 1);

    int silk = 0, body = 0, court = 0;
    for (const PcbLibTrack& t : fp->tracks) {
        if (t.layer == 33) ++silk;
        else if (t.layer == 69) ++body;
        else if (t.layer == 71) ++court;
    }
    CHECK(silk == 6);
    CHECK(body == 4);
    CHECK(court == 4);
    for (const PcbLibArc& a : fp->arcs) {
        CHECK(a.radius == Catch::Approx(0.1).margin(tol));
        CHECK(a.center.x == Catch::Approx(-5.005).margin(tol));
        CHECK(a.center.y == Catch::Approx(2.300).margin(tol));
        CHECK(a.startDeg == 0.0);
        CHECK(a.endDeg == Catch::Approx(360.0).margin(1e-9)); // a full circle
    }
    // THE COURTYARD. The format has no courtyard field: Altium draws a rectangle
    // on a mechanical layer, its own default template uses Mechanical 15 (code
    // 71), and that is what PcbLibFootprint::courtyard() reads by name.
    Vec2d courtMin, courtMax;
    REQUIRE(fp->courtyard(courtMin, courtMax));
    CHECK(courtMin.x == Catch::Approx(-4.255).margin(tol));
    CHECK(courtMax.x == Catch::Approx(4.255).margin(tol));
    CHECK(courtMin.y == Catch::Approx(-3.5).margin(tol));
    CHECK(courtMax.y == Catch::Approx(3.5).margin(tol));

    // The raw form of the same question: one extent per layer that carries
    // artwork. Three of them here — silkscreen 33, body 69, courtyard 71.
    const std::vector<PcbLibLayerExtent> extents = fp->layerExtents();
    REQUIRE(extents.size() == 3);
    CHECK(extents.at(0).layer == 33);
    CHECK(extents.at(1).layer == 69);
    CHECK(extents.at(2).layer == 71);
    CHECK(extents.at(2).items == 4);
    // Layer 33 carries the body frame AND the pin-1 marker circle, so its extent
    // reaches the marker (x = -5.105) on the left and the frame corner on top.
    CHECK(extents.at(0).max.x == Catch::Approx(1.75).margin(tol));
    CHECK(extents.at(0).max.y == Catch::Approx(3.25).margin(tol));

    // Pad bounding box (what a placement check reads): x [-4.005, 4.005],
    // y [-2.765, 2.765]; the footprint's own extent is the courtyard's (8.51 x
    // 7.00) because it is the widest thing drawn.
    Vec2d lo, hi;
    REQUIRE(fp->padBounds(lo, hi));
    CHECK(lo.x == Catch::Approx(-4.005).margin(tol));
    CHECK(hi.x == Catch::Approx(4.005).margin(tol));
    CHECK(lo.y == Catch::Approx(-2.765).margin(tol));
    CHECK(hi.y == Catch::Approx(2.765).margin(tol));
    Vec2d allLo, allHi;
    REQUIRE(fp->drawnBounds(allLo, allHi));
    // The pin-1 marker circles reach x = -5.105, further left than the courtyard.
    CHECK(allLo.x == Catch::Approx(-5.105).margin(tol));
    CHECK(allHi.x == Catch::Approx(4.255).margin(tol));
    CHECK(allLo.y == Catch::Approx(-3.5).margin(tol));
    CHECK(allHi.y == Catch::Approx(3.5).margin(tol));

    // A stream walked to its exact end raises no framing warning: on this file
    // there must be none at all.
    CHECK(lib.warnings.isEmpty());
}
