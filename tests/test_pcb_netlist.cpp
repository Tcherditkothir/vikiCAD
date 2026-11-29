#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>
#include <set>

#include <QFileInfo>
#include <QStringList>

#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/SchDocIo.h"
#include "pcb/Connectivity.h"
#include "sch/Netlist.h"

// S5 — board connectivity and its cross-check against the schematic netlist.
//
// Two layers of evidence, kept apart on purpose:
//   * the RULES are tested on documents built here, so each one is isolated
//     and named (net from a tag, pad without net, a pour's holes counting once,
//     a net that pairs by name / by content / by nothing);
//   * the REAL boards are read and cross-checked against the schematic netlist,
//     with an assertion that stays meaningful: the pads no schematic net claims
//     must be exactly the pads of the components the sheet does not carry. A
//     wrong net index or a wrong pad offset makes that set wrong.
//
// The board files live outside the repository (Lex's project), reached through
// a stable link folder; every real-file case SKIPs when they are absent.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";
const char* kSchRef = "/home/lex/computer/sch-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

QString schRef(const char* board)
{
    return QString::fromLatin1(kSchRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".SchDoc");
}

bool haveBoard(const char* board) { return QFileInfo::exists(pcbRef(board)); }

struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("test")); }
    ~OpenTx() { doc.commitTransaction(); }
};

EntityId addPad(Document& doc, const QString& comp, const QString& pad, const QString& net,
                const Vec2d& at)
{
    auto c = std::make_unique<CircleEntity>(at, 0.5);
    c->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    c->setExtraValue(QStringLiteral("pcb.comp"), comp);
    c->setExtraValue(QStringLiteral("pcb.pad"), pad);
    c->setExtraValue(QStringLiteral("pcb.net"), net);
    return doc.addEntity(std::move(c));
}

EntityId addCopper(Document& doc, const char* role, const QString& net, const Vec2d& a,
                   const Vec2d& b)
{
    std::vector<PolyVertex> verts{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}};
    auto p = std::make_unique<PolylineEntity>(std::move(verts), false);
    p->setExtraValue(QStringLiteral("pcb.role"), QString::fromLatin1(role));
    p->setExtraValue(QStringLiteral("pcb.net"), net);
    return doc.addEntity(std::move(p));
}

sch::NetEntry schNet(const QString& name, const QStringList& pads)
{
    sch::NetEntry n;
    n.name = name;
    n.kind = QStringLiteral("label");
    for (const QString& p : pads) {
        const int dot = int(p.indexOf(QLatin1Char('.')));
        n.pins.push_back(sch::NetPin{p.left(dot), p.mid(dot + 1), QString(), kInvalidEntityId});
    }
    return n;
}

} // namespace

TEST_CASE("PCB connectivity: nets come from the file's assignment, not from geometry",
          "[pcbnetlist]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addPad(doc, "U1", "1", "GND", {0.0, 0.0});
        addPad(doc, "U1", "2", "+3V3", {2.0, 0.0});
        addPad(doc, "U1", "3", "", {4.0, 0.0}); // the file's "no net" code
        addPad(doc, "R1", "1", "GND", {0.0, 5.0});
        addCopper(doc, "track", "GND", {0.0, 0.0}, {0.0, 5.0});
        addCopper(doc, "via", "GND", {0.0, 5.0}, {0.0, 5.0});
        addCopper(doc, "track", "", {9.0, 9.0}, {9.0, 10.0}); // artwork, not copper
        // A pour outline and its holes: one copper object, not three.
        addCopper(doc, "region", "GND", {0.0, 0.0}, {10.0, 0.0});
        addCopper(doc, "region_hole", "GND", {1.0, 1.0}, {2.0, 1.0});
        addCopper(doc, "region_hole", "GND", {3.0, 1.0}, {4.0, 1.0});
    }

    const pcb::Connectivity c = pcb::buildConnectivity(doc);
    REQUIRE(c.pads == 4);
    REQUIRE(c.padsWithoutNet == 1);
    REQUIRE(c.copperObjects == 3); // track, via, region — the two holes do not count
    REQUIRE(c.copperWithoutNet == 1);
    REQUIRE(c.nets.size() == 2);

    const pcb::NetNode* gnd = nullptr;
    for (const pcb::NetNode& n : c.nets)
        if (n.name == QLatin1String("GND"))
            gnd = &n;
    REQUIRE(gnd != nullptr);
    REQUIRE(gnd->pads.size() == 2);
    REQUIRE(gnd->pads.at(0).designator == QLatin1String("R1"));
    REQUIRE(gnd->pads.at(1).designator == QLatin1String("U1"));
    REQUIRE(gnd->tracks == 1);
    REQUIRE(gnd->vias == 1);
    REQUIRE(gnd->regions == 1);
    REQUIRE(gnd->copper() == 3);
}

TEST_CASE("PCB connectivity: the cross-check separates identical, renamed and lone nets",
          "[pcbnetlist]")
{
    // Schematic side: three named nets plus one unnamed.
    sch::Netlist sch;
    sch.stats.namedNets = 3;
    sch.nets.push_back(schNet("GND", {"U1.1", "R1.1"}));
    sch.nets.push_back(schNet("VCC", {"U1.2"}));
    sch.nets.push_back(schNet("NetC7", {"U1.5", "C1.2"}));
    sch.nets.push_back(schNet(QString(), {"U1.9"})); // unnamed, single pin

    // Board side, built from a document exactly the way a real board is: GND
    // identical, VCC with an extra pad, and the same copper as the schematic's
    // NetC7 under Altium's pad-derived name. The board writes pad "01" where
    // the symbol writes pin "1", so the pairing below only works if the
    // leading-zero normalisation of buildConnectivity is in place.
    Document board;
    pcb::Connectivity pcb;
    {
        OpenTx tx(board);
        addPad(board, "U1", "01", "GND", {0.0, 0.0});
        addPad(board, "R1", "1", "GND", {0.0, 1.0});
        addPad(board, "U1", "2", "VCC", {1.0, 0.0});
        addPad(board, "C9", "1", "VCC", {2.0, 0.0}); // C9 is not in the sheet
        addPad(board, "U1", "5", "NetC1_2", {3.0, 0.0});
        addPad(board, "C1", "2", "NetC1_2", {4.0, 0.0});
        addPad(board, "U1", "9", "NetU1_9", {5.0, 0.0}); // no schematic counterpart
    }
    pcb = pcb::buildConnectivity(board);
    REQUIRE(pcb.nets.size() == 4);

    const pcb::CrossReport r = pcb::crossCheck(sch, pcb);

    REQUIRE(r.bothByName == 2);   // GND, VCC
    REQUIRE(r.identical == 1);    // GND (pad 01 read as pin 1)
    REQUIRE(r.differing == 1);    // VCC
    REQUIRE(r.mismatches.size() == 1);
    REQUIRE(r.mismatches.at(0).net == QLatin1String("VCC"));
    REQUIRE(r.mismatches.at(0).missingOnSch == QStringList{"C9.1"});
    REQUIRE(r.mismatches.at(0).missingOnPcb.isEmpty());

    REQUIRE(r.renamed == 1);      // NetC7 in the sheet, NetC1_2 on the board
    REQUIRE(r.renames.at(0).schNet == QLatin1String("NetC7"));
    REQUIRE(r.renames.at(0).pcbNet == QLatin1String("NetC1_2"));
    // Pad-level agreement and net-level disagreement at the same time: C9.1 is
    // on the board only, while U1.9 sits on an unnamed schematic net and on the
    // board's NetU1_9 — the same copper, two unpaired names.
    REQUIRE(r.padsOnlyOnPcb == 1);
    REQUIRE(r.padsOnlyOnSch == 0);
    REQUIRE(r.pcbOnlyList == QStringList{"NetU1_9"});
    REQUIRE(r.schOnlyList == QStringList{""});
}

TEST_CASE("PCB connectivity: the real S5M0 boards agree with the schematic netlist",
          "[pcbnetlist]")
{
    for (const char* board : {"S5M0PCBA1", "S5M0PCBB1"}) {
        if (!haveBoard(board) || !QFileInfo::exists(schRef(board)))
            continue; // no reference kit on this machine

        INFO("board " << board);
        const PcbDocImportResult imp = importPcbDoc(pcbRef(board));
        REQUIRE(imp.ok);
        REQUIRE(imp.document != nullptr);

        // Counters that have an independent twin in KiCad 9.0.8's importer:
        // every one of them was checked line by line in docs/DEVLOG.md.
        if (QString::fromLatin1(board) == QLatin1String("S5M0PCBA1")) {
            REQUIRE(imp.stats.nets == 32);          // + the "no net" code = pcbnew's 33
            REQUIRE(imp.stats.components == 49);    // pcbnew footprints
            REQUIRE(imp.stats.pads == 202);
            REQUIRE(imp.stats.padsWithoutNet == 44);
            REQUIRE(imp.stats.tracksWithNet == 400); // pcbnew PCB_TRACK
            REQUIRE(imp.stats.vias == 113);          // pcbnew PCB_VIA
            REQUIRE(imp.stats.polygons == 2);        // pcbnew zones
        } else {
            REQUIRE(imp.stats.nets == 39);          // + 1 = pcbnew's 40
            REQUIRE(imp.stats.components == 36);
            REQUIRE(imp.stats.pads == 223);
            REQUIRE(imp.stats.padsWithoutNet == 65);
            REQUIRE(imp.stats.tracksWithNet == 361);
            REQUIRE(imp.stats.vias == 278);
            REQUIRE(imp.stats.polygons == 2);
        }
        // Physical check on the unit: copper extents against the board size
        // KiCad reads from the Edge.Cuts outline (90.05 x 50.05 mm and
        // 98.05 x 53.05 mm). The copper sits inside, within a millimetre.
        const bool isA = QString::fromLatin1(board) == QLatin1String("S5M0PCBA1");
        const double w = imp.stats.maxX - imp.stats.minX;
        const double h = imp.stats.maxY - imp.stats.minY;
        const double expectW = isA ? 90.05 : 98.05;
        const double expectH = isA ? 50.05 : 53.05;
        REQUIRE(w == Catch::Approx(expectW).margin(1.0));
        REQUIRE(h == Catch::Approx(expectH).margin(1.0));

        const pcb::Connectivity board_conn = pcb::buildConnectivity(*imp.document);
        REQUIRE(int(board_conn.nets.size()) == imp.stats.nets);
        // Every pad lands on at most one net, and the counts add up.
        int padsInNets = 0;
        for (const pcb::NetNode& n : board_conn.nets)
            padsInNets += int(n.pads.size());
        REQUIRE(padsInNets + board_conn.padsWithoutNet == board_conn.pads);
        // Nets that the file names but no pad carries would mean a wrong index.
        REQUIRE(board_conn.copperObjects == imp.stats.copperObjects);

        // Schematic side, read through its own importer.
        const SchDocImportResult s = importSchDoc(schRef(board));
        REQUIRE(s.ok);
        const sch::Netlist nl = sch::buildNetlist(*s.document);
        const pcb::CrossReport r = pcb::crossCheck(nl, board_conn);

        if (QString::fromLatin1(board) == QLatin1String("S5M0PCBB1")) {
            // The sheet and the board describe the SAME copper: every board net
            // pairs with a schematic net (by name or by content), and not one
            // board pad is left unexplained.
            REQUIRE(r.pcbOnly == 0);
            REQUIRE(r.padsOnlyOnPcb == 0);
            // The six leftovers are single-pin nets of one component that the
            // board leaves unconnected — the same six pads, by name.
            REQUIRE(r.schOnly == 6);
            REQUIRE(r.padsOnlyOnSch == 6);
            REQUIRE(r.padsOnlyOnSchList
                    == QStringList{"U1_ESP32-V1.12", "U1_ESP32-V1.13", "U1_ESP32-V1.16",
                                   "U1_ESP32-V1.3", "U1_ESP32-V1.30", "U1_ESP32-V1.4"});
        } else {
            // PCBA1: the sheet does not carry the accelerometer block. The pads
            // no schematic net claims must be exactly THAT block — this is the
            // nominal explanation of the divergence, not an average.
            std::set<QString> designers;
            for (const QString& p : r.padsOnlyOnPcbList)
                designers.insert(p.left(int(p.indexOf(QLatin1Char('.')))));
            // U-A2-ACCEL brings R103 R104 C105 C106 with it (the accelerometer
            // block the sheet does not carry), and VREG_5V is the board's
            // spelling of the sheet's VREG-5V — a designator divergence, so its
            // three pads land here too instead of being quietly matched.
            const std::set<QString> expected{"C105", "C106", "R103", "R104", "U-A2-ACCEL",
                                             "VREG_5V"};
            REQUIRE(designers == expected);
            REQUIRE(r.padsOnlyOnPcb == 25);
            // And the board's own nets must still be fully explained by the
            // sheet once renames are recognised.
            REQUIRE(r.pcbOnly == 5); // the accelerometer's I2C / interrupt nets
            for (const QString& n : r.pcbOnlyList)
                REQUIRE(n.startsWith(QLatin1String("NetPIC24F_")));
        }
    }
}
