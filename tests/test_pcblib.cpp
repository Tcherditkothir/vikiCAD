#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <cstring>

#include <QByteArray>
#include <QFile>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <zlib.h>

#include "io/altium/CfbWriter.h"
#include "io/altium/PcbLibBlock.h"
#include "io/altium/PcbLibIo.h"
#include "io/altium/PcbLibWriter.h"
#include "pcb/FootprintLib.h"

#include "AltiumLibFixture.h"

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

// The record framing (units, put32, propRecord, padRecord, trackRecord, the
// zlib wrapper) lives in tests/AltiumLibFixture.h: the bridge's test builds its
// libraries from the same file, and one definition is what keeps them honest.
using namespace altiumfixture;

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

// A rectangle DRAWN as four tracks, the way every vendor draws a courtyard.
QByteArray rectTracks(int layer, double half, double widthMm)
{
    QByteArray out;
    out += trackRecord(layer, Vec2d{-half, -half}, Vec2d{half, -half}, widthMm);
    out += trackRecord(layer, Vec2d{half, -half}, Vec2d{half, half}, widthMm);
    out += trackRecord(layer, Vec2d{half, half}, Vec2d{-half, half}, widthMm);
    out += trackRecord(layer, Vec2d{-half, half}, Vec2d{-half, -half}, widthMm);
    return out;
}

// One footprint's three streams, appended to a library being assembled.
void addFootprintStreams(std::vector<altium::CfbStreamBytes>& streams, const QString& name,
                         const QByteArray& data, int records, const char* parameters)
{
    QByteArray header;
    put32(header, records);
    streams.push_back({name + QStringLiteral("/Header"), header});
    streams.push_back({name + QStringLiteral("/Data"), data});
    streams.push_back({name + QStringLiteral("/Parameters"), propRecord(parameters)});
}

// LIB-10 — THE TWO VENDOR CONVENTIONS OF THE COURTYARD, and the one case neither
// convention answers. All numbers are invented for this test; no vendor byte is
// stored. Nothing here is a copy of UltraLibrarian or Altium: it is the ARRANGE-
// MENT those libraries were measured to have (see docs/DEVLOG.md, card LIB-10).
//   BODY15-COURT16  body on Mechanical 15 (±4.0), courtyard on Mechanical 16
//                   (±6.0), pads reaching ±5.0 — a reader that assumes 15
//                   reads the body and refuses a part the vendor drew validly;
//   BOTH-COURT15    15 and 16 both drawn and both containing the pads (±2.0):
//                   Altium's own convention must win and nothing is "rejected";
//   NEITHER         pads reach ±5.0, 15 draws ±4.0 and 16 draws ±4.5: no
//                   rectangle contains them, so the DEFAULT layer (15) is what
//                   the report must name — the control then fails on a rectangle
//                   the vendor really drew, not on a layer this reader picked.
QByteArray syntheticVendorCourtyardLib()
{
    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeader"),
                       QByteArray("PCB 6.0 Binary Library File")});
    streams.push_back({QStringLiteral("Library/Header"), QByteArray(4, '\0')});
    streams.push_back({QStringLiteral("Library/Data"),
                       propRecord("|KIND=Protel_Advanced_PCB_Library|VERSION=3.00|")});

    { // BODY15-COURT16 — the UltraLibrarian arrangement.
        const QString fp = QStringLiteral("BODY15-COURT16");
        QByteArray data;
        QByteArray nameRec;
        nameRec.append(char(0x11));
        nameRec.append(fp.toLatin1());
        put32(data, nameRec.size());
        data += nameRec;
        for (int i = 0; i < 4; ++i)
            data += padRecord(QByteArray::number(i + 1).constData(),
                              Vec2d{i < 2 ? -5.0 : 5.0, i % 2 ? -5.0 : 5.0},
                              Vec2d{1.0, 1.0});
        data += rectTracks(71, 4.0, 0.1); // the BODY
        data += rectTracks(72, 6.0, 0.05); // the COURTYARD
        addFootprintStreams(streams, fp, data, 10,
                            "|PATTERN=BODY15-COURT16|HEIGHT=1.0mm|DESCRIPTION=fixture|");
    }
    { // BOTH-COURT15 — Altium's own arrangement, with a 16 drawn as well.
        const QString fp = QStringLiteral("BOTH-COURT15");
        QByteArray data;
        QByteArray nameRec;
        nameRec.append(char(0x11));
        nameRec.append(fp.toLatin1());
        put32(data, nameRec.size());
        data += nameRec;
        data += padRecord("1", Vec2d{-2.0, 0.0}, Vec2d{1.0, 1.0});
        data += padRecord("2", Vec2d{2.0, 0.0}, Vec2d{1.0, 1.0});
        data += rectTracks(71, 4.0, 0.05);  // the COURTYARD (contains the pads)
        data += rectTracks(72, 6.0, 0.05);  // also drawn, and not preferred
        addFootprintStreams(streams, fp, data, 10,
                            "|PATTERN=BOTH-COURT15|HEIGHT=1.0mm|DESCRIPTION=fixture|");
    }
    { // NEITHER — both rectangles too small for the pads.
        const QString fp = QStringLiteral("NEITHER");
        QByteArray data;
        QByteArray nameRec;
        nameRec.append(char(0x11));
        nameRec.append(fp.toLatin1());
        put32(data, nameRec.size());
        data += nameRec;
        data += padRecord("1", Vec2d{-5.0, 0.0}, Vec2d{1.0, 1.0});
        data += padRecord("2", Vec2d{5.0, 0.0}, Vec2d{1.0, 1.0});
        data += rectTracks(71, 4.0, 0.1);
        data += rectTracks(72, 4.5, 0.05);
        addFootprintStreams(streams, fp, data, 10,
                            "|PATTERN=NEITHER|HEIGHT=1.0mm|DESCRIPTION=fixture|");
    }

    QByteArray out;
    QString error;
    REQUIRE(altium::writeCfb(streams, out, error));
    return out;
}

// The three REAL UltraLibrarian .PcbLib files the card names, when this machine
// has them (BigB: ~/computer/importlib-ref, the LIB-7 reference folder).
const char* kUltraLibrarianRef = "/home/lex/computer/importlib-ref";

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

// LIB-9 — A BARE HOLE IS A FACT OF THE SOURCE, NOT A DEFECT.
//
// The two real UltraLibrarian packages (DEVLOG LIB-9) state a mounting hole with
// `plated = 0` in Altium and `np_thru_hole` in KiCad: the same fact, "no annular
// ring", in two vocabularies. This case follows that fact through EVERY door the
// model has — reader -> block tag `pcb.plated` -> FootprintPad -> .PcbLib writer
// -> reader — because a flag that stops at any one of them is a flag the control
// below will not see.
TEST_CASE("PcbLib: a bare hole keeps its plated flag through the block bridge and back into the "
          "file",
          "[pcblib][writer]")
{
    // 1. THE READER. Pad '1' is a plated through-hole (1.6 mm pad, 0.8 mm drill);
    //    pad 'MH1' is the measured 524265-E shape: a 0.8 mm pad carrying a 1.6 mm
    //    drill, flagged 0. The numbers are the vendor's, not invented.
    const QString name = QStringLiteral("BARE-TEST");
    QByteArray data;
    QByteArray nameRec;
    nameRec.append(char(0x11));
    nameRec.append(name.toLatin1());
    put32(data, nameRec.size());
    data += nameRec;
    data += padRecord("1", Vec2d{-1.27, 0.0}, Vec2d{1.6, 1.6}, 1, 1, 0.8, true);
    data += padRecord("MH1", Vec2d{1.27, 0.0}, Vec2d{0.8, 0.8}, 1, 1, 1.6, false);
    QByteArray header;
    put32(header, 2);
    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeader"),
                       QByteArray("PCB 6.0 Binary Library File")});
    streams.push_back({QStringLiteral("Library/Header"), QByteArray(4, '\0')});
    streams.push_back({QStringLiteral("Library/Data"),
                       propRecord("|KIND=Protel_Advanced_PCB_Library|VERSION=3.00|")});
    streams.push_back({name + QStringLiteral("/Header"), header});
    streams.push_back({name + QStringLiteral("/Data"), data});
    streams.push_back({name + QStringLiteral("/Parameters"),
                       propRecord("|PATTERN=BARE-TEST|HEIGHT=1.6mm|DESCRIPTION=bare hole|")});
    QByteArray bytes;
    QString error;
    REQUIRE(altium::writeCfb(streams, bytes, error));

    const PcbLibLibrary lib = readPcbLibBytes(bytes, QStringLiteral("bare.PcbLib"));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    const PcbLibFootprint* fp = lib.find(name);
    REQUIRE(fp != nullptr);
    REQUIRE(fp->padCount() == 2);
    const auto padByName = [](const PcbLibFootprint& f, const char* d) -> const PcbLibPad* {
        for (const PcbLibPad& p : f.pads)
            if (p.designator == QString::fromLatin1(d))
                return &p;
        return nullptr;
    };
    const double tol = 2.6e-6;
    REQUIRE(padByName(*fp, "1") != nullptr);
    REQUIRE(padByName(*fp, "MH1") != nullptr);
    CHECK(padByName(*fp, "1")->plated);
    CHECK(padByName(*fp, "1")->holeSize == Catch::Approx(0.8).margin(tol));
    CHECK_FALSE(padByName(*fp, "MH1")->plated);
    CHECK(padByName(*fp, "MH1")->holeSize == Catch::Approx(1.6).margin(tol));

    // 2. THE BRIDGE: the flag reaches the pad entity as `pcb.plated` "1"/"0",
    //    beside the drill it already carried.
    BlockDef block;
    const PcbLibBlockResult forward = buildPcbLibBlock(*fp, block);
    INFO(forward.error.toStdString());
    REQUIRE(forward.ok);
    QString mh1Plated;
    QString p1Plated;
    bool sawHoleOnMh1 = false;
    for (const auto& e : block.entities) {
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        const QString d = e->extra().value(QStringLiteral("pcb.pad")).toString();
        if (d == QLatin1String("MH1")) {
            mh1Plated = e->extra().value(QLatin1String(pcb::kPadPlatedKey)).toString();
            sawHoleOnMh1 = e->extra().value(QLatin1String(pcb::kPadHoleKey)).toDouble()
                           == Catch::Approx(1.6).margin(tol);
        } else if (d == QLatin1String("1")) {
            p1Plated = e->extra().value(QLatin1String(pcb::kPadPlatedKey)).toString();
        }
    }
    CHECK(mh1Plated == QStringLiteral("0"));
    CHECK(p1Plated == QStringLiteral("1"));
    CHECK(sawHoleOnMh1);

    // 3. THE MODEL: what a control reads. An ABSENT tag means plated, so the
    //    default is checked too — a `.vkd` written before this card.
    const std::vector<pcb::FootprintPad> pads = pcb::readBlockPads(block);
    REQUIRE(pads.size() == 2);
    bool sawMh1 = false;
    bool saw1 = false;
    for (const pcb::FootprintPad& p : pads) {
        if (p.designator == QLatin1String("MH1")) {
            sawMh1 = true;
            CHECK_FALSE(p.plated);
            CHECK(p.holeMm == Catch::Approx(1.6).margin(tol));
        } else if (p.designator == QLatin1String("1")) {
            saw1 = true;
            CHECK(p.plated);
        }
    }
    CHECK(sawMh1);
    CHECK(saw1);
    CHECK(pcb::padPlatedFromTag(QJsonValue(), true));                       // absent = plated
    CHECK_FALSE(pcb::padPlatedFromTag(QJsonValue(QStringLiteral("0")), true));
    CHECK_FALSE(pcb::padPlatedFromTag(QJsonValue(false), true));
    CHECK(pcb::padPlatedFromTag(QJsonValue(0.0), false) == false);
    CHECK(pcb::padPlatedFromTag(QJsonValue(QStringLiteral("1")), false));

    // 4. THE WRITER, in both directions: exporting the block states the flag in
    //    the file, and the file read back still says plated 0 for the bare hole.
    const PcbLibBlockExport exported = pcbLibFootprintFromBlock(block);
    INFO(exported.error.toStdString());
    REQUIRE(exported.ok);
    REQUIRE(exported.footprint.pads.size() == 2);
    QByteArray written;
    REQUIRE(writePcbLibBytes({exported.footprint}, written, error));
    const PcbLibLibrary lib2 = readPcbLibBytes(written, QStringLiteral("written.PcbLib"));
    INFO(lib2.error.toStdString());
    REQUIRE(lib2.ok);
    const PcbLibFootprint* back = lib2.find(name);
    REQUIRE(back != nullptr);
    REQUIRE(padByName(*back, "MH1") != nullptr);
    CHECK_FALSE(padByName(*back, "MH1")->plated);
    CHECK(padByName(*back, "MH1")->holeSize == Catch::Approx(1.6).margin(tol));
    CHECK(padByName(*back, "1")->plated);
    // The whole footprint, not just the flag: the digest covers every stated
    // field, the plated byte included.
    CHECK(pcbLibFootprintDigest(*back) == pcbLibFootprintDigest(*fp));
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

// LIB-10 — THE COURTYARD IS READ, NOT ASSUMED.
//
// Two real vendors put the rectangle on different mechanical layers, and the
// format states no courtyard field at all: Altium's OWN libraries draw the
// courtyard on Mechanical 15 with the body on 69 (`LDL1117S50R_.IntLib`), while
// UltraLibrarian draws the BODY on 15 and the COURTYARD on 16 (three packages,
// measured — see docs/DEVLOG.md). The discriminating question is the one a
// courtyard exists to answer — does the rectangle CONTAIN the pads? — and the
// answer is NAMED, so no report has to guess which layer was read, nor hide
// which one was skipped.
TEST_CASE("PcbLib: the courtyard is read from the layer that contains the pads", "[pcblib]")
{
    const PcbLibLibrary lib =
        readPcbLibBytes(syntheticVendorCourtyardLib(), QStringLiteral("vendor"));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    QStringList names = lib.names();
    names.sort();
    CHECK(names.join(QLatin1Char('|'))
          == QStringLiteral("BODY15-COURT16|BOTH-COURT15|NEITHER"));
    const double tol = 2.6e-5;

    SECTION("Mechanical 15 is the body: the courtyard comes from 16, and it is said")
    {
        const PcbLibFootprint* fp = lib.find(QStringLiteral("BODY15-COURT16"));
        REQUIRE(fp != nullptr);
        const PcbLibCourtyard c = fp->courtyardRect();
        REQUIRE(c.found);
        CHECK(c.layer == 72);
        CHECK(c.rejectedLayer == 71);
        CHECK(c.min.x == Catch::Approx(-6.0).margin(tol));
        CHECK(c.min.y == Catch::Approx(-6.0).margin(tol));
        CHECK(c.max.x == Catch::Approx(6.0).margin(tol));
        CHECK(c.max.y == Catch::Approx(6.0).margin(tol));
        // The reduced answer is the same rectangle: one answer, two shapes.
        Vec2d lo, hi;
        REQUIRE(fp->courtyard(lo, hi));
        CHECK(lo.x == Catch::Approx(-6.0).margin(tol));
        CHECK(hi.y == Catch::Approx(6.0).margin(tol));

        // The block names WHERE it was read and WHICH layer it did not use —
        // that pair is what makes a fallback auditable downstream.
        BlockDef block;
        const PcbLibBlockResult made = buildPcbLibBlock(*fp, block);
        REQUIRE(made.ok);
        const QJsonObject bag = block.meta.value(QString::fromLatin1(pcb::kBlockMetaKey)).toObject();
        const QJsonObject court = bag.value(QStringLiteral("courtyard")).toObject();
        CHECK(court.value(QStringLiteral("layer")).toString() == QStringLiteral("MECH16"));
        CHECK(court.value(QStringLiteral("rejected_layer")).toString()
              == QStringLiteral("MECH15"));
        CHECK(court.value(QStringLiteral("w")).toDouble() == Catch::Approx(12.0).margin(tol));
        // ... and the metadata reads back into the model's own field.
        pcb::FootprintEntry entry;
        QString metaError;
        REQUIRE(pcb::footprintMeta(block.meta, entry, &metaError));
        CHECK(entry.courtyardLayer == QStringLiteral("MECH16"));
        CHECK(entry.courtyardRejectedLayer == QStringLiteral("MECH15"));
        CHECK(made.notes.join(QLatin1Char('\n'))
                  .contains(QStringLiteral("does not contain the pads")));
    }

    SECTION("Mechanical 15 holds the courtyard: it wins, and nothing is rejected")
    {
        const PcbLibFootprint* fp = lib.find(QStringLiteral("BOTH-COURT15"));
        REQUIRE(fp != nullptr);
        const PcbLibCourtyard c = fp->courtyardRect();
        REQUIRE(c.found);
        CHECK(c.layer == 71);
        CHECK(c.rejectedLayer == 0);
        CHECK(c.max.x == Catch::Approx(4.0).margin(tol));
        BlockDef block;
        REQUIRE(buildPcbLibBlock(*fp, block).ok);
        const QJsonObject court =
            block.meta.value(QString::fromLatin1(pcb::kBlockMetaKey))
                .toObject()
                .value(QStringLiteral("courtyard"))
                .toObject();
        CHECK(court.value(QStringLiteral("layer")).toString() == QStringLiteral("MECH15"));
        CHECK_FALSE(court.contains(QStringLiteral("rejected_layer")));
    }

    SECTION("neither rectangle holds the pads: the default layer is named, so the control fails on it")
    {
        const PcbLibFootprint* fp = lib.find(QStringLiteral("NEITHER"));
        REQUIRE(fp != nullptr);
        const PcbLibCourtyard c = fp->courtyardRect();
        REQUIRE(c.found);
        CHECK(c.layer == 71);      // Altium's default, not a layer this reader invented
        CHECK(c.rejectedLayer == 0); // nothing was preferred over it
        CHECK(c.max.x == Catch::Approx(4.0).margin(tol));
    }
}

// THE REAL VENDOR PACKAGES. The three UltraLibrarian .PcbLib files of the LIB-7
// reference folder (skipped when a machine does not have them): each one's
// courtyard is on Mechanical 16, and each rectangle really contains the pads —
// which is exactly what a reader assuming Mechanical 15 (the body) denies.
TEST_CASE("PcbLib: the real UltraLibrarian packages draw their courtyard on Mechanical 16",
          "[pcblib][ref]")
{
    const QString root = QString::fromLatin1(kUltraLibrarianRef);
    struct Expect {
        const char* lib;
        const char* footprint;
        int layer;
        int rejected;
    };
    const Expect cases[] = {
        {"stm32/Altium/QFP50P2200X2200X160-144N.PcbLib", "QFP50P2200X2200X160-144N", 72, 71},
        {"div/Altium/524265E.PcbLib", "524265E", 72, 71},
        {"b2b/Altium/B2BXHAMLFSN.PcbLib", "B2BXHAMLFSN", 71, 0},
    };
    if (!QFile::exists(root + QStringLiteral("/") + QString::fromLatin1(cases[0].lib)))
        SKIP("the LIB-7 reference folder is not on this machine");

    for (const Expect& e : cases) {
        INFO(e.lib);
        const PcbLibLibrary lib =
            readPcbLib(root + QStringLiteral("/") + QString::fromLatin1(e.lib));
        INFO(lib.error.toStdString());
        REQUIRE(lib.ok);
        const PcbLibFootprint* fp = lib.find(QString::fromLatin1(e.footprint));
        REQUIRE(fp != nullptr);
        const PcbLibCourtyard c = fp->courtyardRect();
        REQUIRE(c.found);
        CHECK(c.layer == e.layer);
        CHECK(c.rejectedLayer == e.rejected);
        Vec2d padLo, padHi;
        REQUIRE(fp->padBounds(padLo, padHi));
        CHECK(c.min.x <= padLo.x);
        CHECK(c.min.y <= padLo.y);
        CHECK(c.max.x >= padHi.x);
        CHECK(c.max.y >= padHi.y);
    }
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
    // LIB-10: THE COUNTER-EXAMPLE that forbids "just read Mechanical 16". This
    // library is Altium's own: its courtyard IS Mechanical 15 (and the body is
    // on 69), so 15 wins here even though UltraLibrarian uses 16.
    CHECK(fp->courtyardRect().layer == 71);
    CHECK(fp->courtyardRect().rejectedLayer == 0);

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


// ---------------------------------------------------------------------------
// LIB-3 — THE WRITER (io/altium/PcbLibWriter.h).
//
// The reader above is judged on files built by tests/AltiumLibFixture.h, whose
// framing is written INDEPENDENTLY of the writer: a symmetric bug in both would
// otherwise cancel out. These cases are the other direction, and they close the
// loop: a footprint STATED here, written, read back, compared field by field and
// by digest — and for the real library, read, written, read again, same digest.
namespace {

// A footprint that exercises every record kind the writer encodes. Every number
// is a multiple of Altium's unit (1/10 000 mil), so the read back can be compared
// EXACTLY rather than approximately.
PcbLibPad testPad(const char* designator, double x, double y, double sx, double sy, int shape,
                  int layer)
{
    PcbLibPad p;
    p.designator = QString::fromLatin1(designator);
    p.position = Vec2d{x, y};
    p.topSize = p.midSize = p.botSize = Vec2d{sx, sy};
    p.shape = shape;
    p.layer = layer;
    return p;
}

PcbLibFootprint richFootprint()
{
    PcbLibFootprint fp;
    fp.name = QStringLiteral("RICH-1");
    fp.statedPattern = fp.name;
    fp.description = QStringLiteral("written by the writer's own test");
    fp.heightMm = 0.635;

    fp.pads.push_back(testPad("1", -0.8255, 0.0, 1.905, 0.635, 2, 1)); // rect
    fp.pads.push_back(testPad("2", 0.8255, 0.0, 1.905, 0.635, 1, 1));  // oval (code 1, two sides)
    PcbLibPad through = testPad("3", 0.0, 2.54, 1.27, 1.27, 1, 74);    // through-hole
    through.holeSize = 0.635;
    through.plated = true;
    fp.pads.push_back(through);

    PcbLibTrack track;
    track.start = Vec2d{-1.27, -0.9525};
    track.end = Vec2d{1.27, -0.9525};
    track.width = 0.127;
    track.layer = 33;
    fp.tracks.push_back(track);

    PcbLibArc arc;
    arc.center = Vec2d{-2.54, 0.0};
    arc.radius = 0.254;
    arc.startDeg = 0.0;
    arc.endDeg = 360.0;
    arc.width = 0.127;
    arc.layer = 33;
    fp.arcs.push_back(arc);

    PcbLibFill fill;
    fill.corner1 = Vec2d{-0.635, 1.27};
    fill.corner2 = Vec2d{0.635, 1.905};
    fill.rotationDeg = 0.0;
    fill.layer = 71;
    fp.fills.push_back(fill);

    PcbLibRegion region;
    region.outline = {Vec2d{-3.81, -3.81}, Vec2d{3.81, -3.81}, Vec2d{3.81, 3.81},
                      Vec2d{-3.81, 3.81}};
    region.layer = 69;
    fp.regions.push_back(region);

    PcbLibText text;
    text.text = QStringLiteral("R1");
    text.position = Vec2d{0.0, -1.524};
    text.height = 1.27;
    text.rotationDeg = 90.0;
    text.layer = 33;
    fp.texts.push_back(text);

    return fp;
}

// When two digests disagree, say WHICH field moved: a hash mismatch with no
// explanation costs an hour of bisecting.
QString digestDifference(const PcbLibFootprint& a, const PcbLibFootprint& b)
{
    const QStringList la = pcbLibFootprintDigestLines(a);
    const QStringList lb = pcbLibFootprintDigestLines(b);
    QString out;
    for (int i = 0; i < std::max(la.size(), lb.size()); ++i) {
        const QString x = i < la.size() ? la.at(i) : QStringLiteral("<none>");
        const QString y = i < lb.size() ? lb.at(i) : QStringLiteral("<none>");
        if (x != y)
            out += QStringLiteral("line %1: '%2' vs '%3'\n").arg(i).arg(x, y);
    }
    return out.isEmpty() ? QStringLiteral("(<no line differs: the digest input is the same)") : out;
}

} // namespace

TEST_CASE("PcbLib writer: a stated footprint comes back field by field with the same digest",
          "[pcblib][writer]")
{
    const PcbLibFootprint stated = richFootprint();

    QByteArray bytes;
    QString error;
    REQUIRE(writePcbLibBytes({stated}, bytes, error));
    INFO(error.toStdString());

    // REPRODUCIBLE: the same input hands back the same bytes, so nothing here
    // depends on where the writer happens to put a sector.
    QByteArray again;
    REQUIRE(writePcbLibBytes({stated}, again, error));
    CHECK(again == bytes);
    const char cfbMagic[4] = {char(0xD0), char(0xCF), char(0x11), char(0xE0)};
    CHECK(bytes.startsWith(QByteArray(cfbMagic, 4)));

    const PcbLibLibrary lib = readPcbLibBytes(bytes, QStringLiteral("written.PcbLib"));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    // A stream the writer built must not need a special tolerance: the Header
    // agrees with the walk, the name record agrees with the storage, the
    // PATTERN agrees with the name — no warning at all.
    CHECK(lib.warnings.isEmpty());
    REQUIRE(lib.stats.footprints == 1);
    CHECK(lib.names() == QStringList{QStringLiteral("RICH-1")});

    const PcbLibFootprint* back = lib.find(QStringLiteral("RICH-1"));
    REQUIRE(back != nullptr);

    // THE DIGEST IS THE CONTRACT: every field of the read result, at the
    // resolution the format holds, folded into one string.
    INFO("stated " << pcbLibFootprintDigest(stated).toStdString() << " read "
                   << pcbLibFootprintDigest(*back).toStdString());
    INFO(digestDifference(stated, *back).toStdString());
    // The number the card asks for, printed even on success: Catch2's WARN is not
    // an assertion, and a round-trip proof whose digest is invisible in the log
    // is a proof nobody can quote.
    WARN("RICH-1 digest " << pcbLibFootprintDigest(stated).toStdString() << " -> "
                          << pcbLibFootprintDigest(*back).toStdString());
    CHECK(pcbLibFootprintDigest(*back) == pcbLibFootprintDigest(stated));

    // …and field by field, so a failure says WHICH record went wrong.
    CHECK(back->heightMm == Catch::Approx(0.635).margin(1e-9));
    CHECK(back->description == stated.description);
    CHECK(back->statedPattern == stated.statedPattern);
    CHECK(back->skippedRecords == 0);
    REQUIRE(back->pads.size() == 3);
    const double tol = 2.6e-6; // one Altium unit
    CHECK(back->pads.at(0).designator == QStringLiteral("1"));
    CHECK(back->pads.at(0).position.x == Catch::Approx(-0.8255).margin(tol));
    CHECK(back->pads.at(0).topSize.x == Catch::Approx(1.905).margin(tol));
    CHECK(back->pads.at(0).shape == 2);
    CHECK_FALSE(back->pads.at(0).isOval());
    CHECK(back->pads.at(1).shape == 1);
    CHECK(back->pads.at(1).isOval()); // 1.905 x 0.635 = a stadium
    CHECK(back->pads.at(2).layer == 74);
    CHECK(back->pads.at(2).holeSize == Catch::Approx(0.635).margin(tol));
    CHECK(back->pads.at(2).plated);
    CHECK(back->pads.at(2).toLayer == -1); // the short form states no range
    CHECK(back->pads.at(2).holeRotationDeg == 0.0);
    REQUIRE(back->tracks.size() == 1);
    CHECK(back->tracks.at(0).layer == 33);
    CHECK(back->tracks.at(0).width == Catch::Approx(0.127).margin(tol));
    CHECK(back->tracks.at(0).start.y == Catch::Approx(-0.9525).margin(tol));
    REQUIRE(back->arcs.size() == 1);
    CHECK(back->arcs.at(0).radius == Catch::Approx(0.254).margin(tol));
    CHECK(back->arcs.at(0).startDeg == 0.0);
    CHECK(back->arcs.at(0).endDeg == 360.0);
    REQUIRE(back->fills.size() == 1);
    CHECK(back->fills.at(0).corner1.y == Catch::Approx(1.27).margin(tol));
    CHECK(back->fills.at(0).corner2.x == Catch::Approx(0.635).margin(tol));
    REQUIRE(back->regions.size() == 1);
    CHECK(back->regions.at(0).outline.size() == 4);
    CHECK(back->regions.at(0).holes == 0);
    REQUIRE(back->texts.size() == 1);
    CHECK(back->texts.at(0).text == QStringLiteral("R1"));
    CHECK(back->texts.at(0).height == Catch::Approx(1.27).margin(tol));
    CHECK(back->texts.at(0).position.y == Catch::Approx(-1.524).margin(tol));
    CHECK(back->texts.at(0).rotationDeg == Catch::Approx(90.0).margin(1e-9));

    // The courtyard is DERIVED from layer 71 — this fixture draws one there.
    Vec2d courtLo, courtHi;
    REQUIRE(back->courtyard(courtLo, courtHi));
    CHECK(courtLo.x == Catch::Approx(-0.635).margin(tol));
    CHECK(courtHi.y == Catch::Approx(1.905).margin(tol));
    // LIB-10: and the layer is NAMED, because the format states no courtyard
    // field and another vendor draws the same rectangle on Mechanical 16.
    CHECK(back->courtyardRect().layer == 71);
    CHECK(back->courtyardRect().rejectedLayer == 0);

    // THE FILE ON DISK, and the report that says it reads back.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("RICH-1.PcbLib"));
    const PcbLibWriteReport report = writePcbLibFile(path, {stated});
    INFO(report.error.toStdString());
    REQUIRE(report.ok);
    CHECK(report.verified);
    CHECK(report.footprints == 1);
    CHECK(report.pads == 3);
    CHECK(report.tracks == 1);
    CHECK(report.arcs == 1);
    CHECK(report.fills == 1);
    CHECK(report.regions == 1);
    CHECK(report.texts == 1);
    CHECK(report.models == 0);
    CHECK(report.bytes > 0);
    CHECK(report.sha256.size() == 64);
    CHECK(report.digest == pcbLibFootprintDigest(stated));
    CHECK(looksLikePcbLib(path));
    CHECK_FALSE(report.named.isEmpty()); // the layer stack is always named
}

TEST_CASE("PcbLib writer: the native block bridge exports geometry that reads back as the same "
          "footprint",
          "[pcblib][writer]")
{
    // THE NATIVE PATH: a footprint block (what share/footprints/*.vkd holds and
    // what FOOTPRINT pours) becomes a library file.
    const PcbLibFootprint invented = richFootprint();
    BlockDef block;
    const PcbLibBlockResult forward = buildPcbLibBlock(invented, block);
    INFO(forward.error.toStdString());
    REQUIRE(forward.ok);

    const PcbLibBlockExport exported = pcbLibFootprintFromBlock(block);
    INFO(exported.error.toStdString());
    REQUIRE(exported.ok);
    CHECK(exported.footprint.name == invented.name);
    CHECK(exported.footprint.heightMm == Catch::Approx(0.635).margin(1e-9));

    // Pads: designator, position, size, shape and layer survive the round trip
    // through the block and back — through pcb::padFrame, never a private copy.
    REQUIRE(exported.footprint.pads.size() == 3);
    const double tol = 2.6e-6;
    for (int i = 0; i < 3; ++i) {
        INFO("pad index " << i);
        const PcbLibPad& a = invented.pads[size_t(i)];
        const PcbLibPad& b = exported.footprint.pads[size_t(i)];
        CHECK(b.designator == a.designator);
        CHECK(b.position.x == Catch::Approx(a.position.x).margin(tol));
        CHECK(b.position.y == Catch::Approx(a.position.y).margin(tol));
        CHECK(b.topSize.x == Catch::Approx(a.topSize.x).margin(tol));
        CHECK(b.topSize.y == Catch::Approx(a.topSize.y).margin(tol));
        CHECK(b.shape == a.shape); // circle/oval = 1, rect = 2, octagon = 3
        CHECK(b.layer == a.layer);
        // LIB-6: the drill survives the block, in both directions. Pad 3 is the
        // through-hole one (0.635 mm); reading the block back must state it, and
        // exporting the block must state it again instead of a surface pad.
        CHECK(b.holeSize == Catch::Approx(a.holeSize).margin(tol));
    }
    // The contour, the pin-1 marker circle, the fill, the region and the text.
    REQUIRE(exported.footprint.tracks.size() == 1);
    CHECK(exported.footprint.tracks.at(0).start.y == Catch::Approx(-0.9525).margin(tol));
    REQUIRE(exported.footprint.arcs.size() == 1);
    CHECK(exported.footprint.arcs.at(0).radius == Catch::Approx(0.254).margin(1e-6));
    CHECK(exported.footprint.arcs.at(0).center.x == Catch::Approx(-2.54).margin(1e-6));
    CHECK(exported.footprint.arcs.at(0).startDeg == Catch::Approx(0.0).margin(1e-6));
    CHECK(exported.footprint.arcs.at(0).endDeg == Catch::Approx(360.0).margin(1e-6));
    REQUIRE(exported.footprint.fills.size() == 1);
    CHECK(exported.footprint.fills.at(0).corner1.y == Catch::Approx(1.27).margin(tol));
    REQUIRE(exported.footprint.regions.size() == 1);
    CHECK(exported.footprint.regions.at(0).outline.size() == 4);
    REQUIRE(exported.footprint.texts.size() == 1);
    CHECK(exported.footprint.texts.at(0).text == QStringLiteral("R1"));
    CHECK(exported.footprint.texts.at(0).rotationDeg == Catch::Approx(90.0).margin(1e-6));

    // WRITE IT, READ IT, and build the block again: the digest of what the file
    // states is a FIXED POINT of the bridge. That is the property that makes the
    // export reproducible instead of "close enough".
    QByteArray bytes;
    QString error;
    REQUIRE(writePcbLibBytes({exported.footprint}, bytes, error));
    const PcbLibLibrary lib = readPcbLibBytes(bytes, QStringLiteral("bridge.PcbLib"));
    INFO(lib.error.toStdString());
    REQUIRE(lib.ok);
    CHECK(lib.warnings.isEmpty());
    const PcbLibFootprint* back = lib.find(QStringLiteral("RICH-1"));
    REQUIRE(back != nullptr);

    BlockDef second;
    const PcbLibBlockResult forwardAgain = buildPcbLibBlock(*back, second);
    REQUIRE(forwardAgain.ok);
    const PcbLibBlockExport again = pcbLibFootprintFromBlock(second);
    INFO(again.error.toStdString());
    REQUIRE(again.ok);
    INFO("read " << pcbLibFootprintDigest(*back).toStdString() << " exported "
                 << pcbLibFootprintDigest(again.footprint).toStdString());
    INFO(digestDifference(*back, again.footprint).toStdString());
    WARN("bridge fixed point " << pcbLibFootprintDigest(*back).toStdString() << " -> "
                               << pcbLibFootprintDigest(again.footprint).toStdString());
    CHECK(pcbLibFootprintDigest(again.footprint) == pcbLibFootprintDigest(*back));
}

// THE CARD'S ACCEPTANCE CASE, in the other direction: the real library's
// footprint, written to a NEW .PcbLib, reads back with the same geometry AND the
// same digest — 3D body included, byte for byte.
TEST_CASE("PcbLib writer: the real SOT230P700X180-4N round-trips with the same digest",
          "[pcblib][writer][ref]")
{
    if (!QFile::exists(QString::fromLatin1(kRealIntLib)))
        SKIP("LDL1117S50R_.IntLib is not on this machine (vault mount absent)");

    const PcbLibLibrary source = readPcbLib(QString::fromLatin1(kRealIntLib));
    INFO(source.error.toStdString());
    REQUIRE(source.ok);
    const PcbLibFootprint* fp = source.find(QStringLiteral("SOT230P700X180-4N"));
    REQUIRE(fp != nullptr);
    // The source file itself raises no warning; the copy must not either.
    CHECK(source.warnings.isEmpty());
    const QString before = pcbLibFootprintDigest(*fp);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("SOT230.PcbLib"));
    const PcbLibWriteReport report = writePcbLibFile(path, {*fp});
    INFO(report.error.toStdString());
    REQUIRE(report.ok);
    CHECK(report.verified);
    CHECK(report.footprints == 1);
    CHECK(report.pads == 4);
    CHECK(report.tracks == 14);
    CHECK(report.arcs == 2);
    CHECK(report.models == 1);
    CHECK(looksLikePcbLib(path));

    const PcbLibLibrary back = readPcbLib(path);
    INFO(back.error.toStdString());
    REQUIRE(back.ok);
    CHECK(back.warnings.isEmpty());
    CHECK(back.names() == QStringList{QStringLiteral("SOT230P700X180-4N")});
    const PcbLibFootprint* fp2 = back.find(QStringLiteral("SOT230P700X180-4N"));
    REQUIRE(fp2 != nullptr);

    INFO("digest " << before.toStdString() << " -> "
                   << pcbLibFootprintDigest(*fp2).toStdString());
    INFO(digestDifference(*fp, *fp2).toStdString());
    WARN("SOT230P700X180-4N digest " << before.toStdString() << " -> "
                                     << pcbLibFootprintDigest(*fp2).toStdString());
    CHECK(pcbLibFootprintDigest(*fp2) == before);

    // The numbers the card names, on the copy: pad count, sizes, positions to
    // 1 nm, layers, height, courtyard.
    REQUIRE(fp2->padCount() == 4);
    const double tol = 1e-6; // 1 nm
    struct Expect {
        const char* designator;
        double x, y, sx, sy;
    } const expected[4] = {{"1", -3.015, 2.300, 1.98, 0.93},
                           {"2", -3.015, 0.000, 1.98, 0.93},
                           {"3", -3.015, -2.300, 1.98, 0.93},
                           {"4", 3.015, 0.000, 1.98, 3.23}};
    for (const Expect& e : expected) {
        const PcbLibPad* p = nullptr;
        for (const PcbLibPad& candidate : fp2->pads)
            if (candidate.designator == QString::fromLatin1(e.designator))
                p = &candidate;
        INFO("pad " << e.designator);
        REQUIRE(p != nullptr);
        CHECK(p->position.x == Catch::Approx(e.x).margin(tol));
        CHECK(p->position.y == Catch::Approx(e.y).margin(tol));
        CHECK(p->topSize.x == Catch::Approx(e.sx).margin(tol));
        CHECK(p->topSize.y == Catch::Approx(e.sy).margin(tol));
        CHECK(p->layer == 1);
        CHECK(p->holeSize == 0.0);
    }
    CHECK(fp2->heightMm == Catch::Approx(fp->heightMm).margin(1e-9));
    Vec2d lo1, hi1, lo2, hi2;
    REQUIRE(fp->courtyard(lo1, hi1));
    REQUIRE(fp2->courtyard(lo2, hi2));
    CHECK(lo2.x == Catch::Approx(lo1.x).margin(tol));
    CHECK(hi2.x == Catch::Approx(hi1.x).margin(tol));
    CHECK(lo2.y == Catch::Approx(lo1.y).margin(tol));
    CHECK(hi2.y == Catch::Approx(hi1.y).margin(tol));

    // THE 3D BODY: the reference is a record, the body is the vendor's STEP
    // stream. It travels VERBATIM — same bytes, same compression flag — because
    // the read result carries them; nothing here invents a body.
    REQUIRE(fp2->models.size() == 1);
    CHECK(fp2->models.at(0).id == fp->models.at(0).id);
    CHECK(fp2->models.at(0).name == fp->models.at(0).name);
    CHECK(fp2->models.at(0).embedded);
    CHECK(fp2->models.at(0).body == fp->models.at(0).body);
    CHECK(fp2->models.at(0).streamCompressed);
    CHECK(fp2->models.at(0).streamBytes == fp->models.at(0).streamBytes);
}

TEST_CASE("PcbLib writer: what cannot be written faithfully is refused by name",
          "[pcblib][writer]")
{
    QByteArray bytes;
    QString error;

    CHECK_FALSE(writePcbLibBytes({}, bytes, error));
    CHECK(error.contains(QStringLiteral("at least one")));

    // Two footprints cannot share a storage name.
    const PcbLibFootprint one = richFootprint();
    CHECK_FALSE(writePcbLibBytes({one, one}, bytes, error));
    CHECK(error.contains(QStringLiteral("two footprints")));

    // A region whose HOLES the read result counts but does not carry.
    {
        PcbLibFootprint fp = richFootprint();
        fp.regions[0].holes = 2;
        CHECK_FALSE(writePcbLibBytes({fp}, bytes, error));
        CHECK(error.contains(QStringLiteral("hole")));
    }
    // A pad with no designator: the reader would rename it '(unnumbered)'.
    {
        PcbLibFootprint fp = richFootprint();
        fp.pads[0].designator.clear();
        CHECK_FALSE(writePcbLibBytes({fp}, bytes, error));
        CHECK(error.contains(QStringLiteral("designator")));
    }
    // An embedded body without its bytes is a file that lies about itself.
    {
        PcbLibFootprint fp = richFootprint();
        PcbLibModel model;
        model.name = QStringLiteral("part.STEP");
        model.id = QStringLiteral("{11111111-2222-3333-4444-555555555555}");
        model.embedded = true;
        fp.models.push_back(model);
        CHECK_FALSE(writePcbLibBytes({fp}, bytes, error));
        CHECK(error.contains(QStringLiteral("EMBED")));
    }
    // A text with no string is dropped by the reader, so it cannot round-trip.
    {
        PcbLibFootprint fp = richFootprint();
        fp.texts[0].text.clear();
        CHECK_FALSE(writePcbLibBytes({fp}, bytes, error));
        CHECK(error.contains(QStringLiteral("no string")));
    }
    // A name that is not Latin-1 would differ between the record and the
    // directory, which is exactly the kind of quiet mismatch this refuses.
    {
        PcbLibFootprint fp = richFootprint();
        fp.name = QStringLiteral("Ø60-Ω");
        CHECK_FALSE(writePcbLibBytes({fp}, bytes, error));
        CHECK(error.contains(QStringLiteral("Latin-1")));
    }

    // A footprint whose anchor is not the origin would MOVE: a library states no
    // anchor, the origin is the frame.
    {
        PcbLibFootprint fp = richFootprint();
        fp.anchor = Vec2d{1.0, 0.0};
        CHECK_FALSE(writePcbLibBytes({fp}, bytes, error));
        CHECK(error.contains(QStringLiteral("anchor")));
    }

    // A REFUSAL LEAVES NO FILE BEHIND.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("refused.PcbLib"));
    PcbLibFootprint broken = richFootprint();
    broken.regions[0].holes = 1;
    const PcbLibWriteReport report = writePcbLibFile(path, {broken});
    CHECK_FALSE(report.ok);
    CHECK_FALSE(report.error.isEmpty());
    CHECK_FALSE(QFile::exists(path));
}
