#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "sch/Hierarchy.h"
#include "sch/Netlist.h"
#include "sch/TitleBlock.h"

// S3.4 — MULTI-SHEET RESOLUTION and the TITLE BLOCK.
//
// The documents are built with the same primitives the editor uses (a sheet
// symbol is a box carrying `sch.sheetfile`, an entry is a glyph on its border,
// a port is a hierarchical port), saved as real .vkd files and re-read from
// disk: the hierarchy is resolved through the FILES, exactly as it is in use,
// not through an in-memory graph that could not exist.

using namespace viki;

namespace {

struct OpenTx {
    Document& doc;
    explicit OpenTx(Document& d) : doc(d) { doc.beginTransaction(QStringLiteral("test")); }
    ~OpenTx() { doc.commitTransaction(); }
};

EntityId addWire(Document& doc, std::vector<Vec2d> pts)
{
    std::vector<PolyVertex> verts;
    for (const Vec2d& p : pts)
        verts.push_back(PolyVertex{p, 0.0});
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), false);
    poly->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("wire"));
    return doc.addEntity(std::move(poly));
}

EntityId addPin(Document& doc, const Vec2d& body, const Vec2d& tip, const QString& ref,
                const QString& number, const QString& name = QString())
{
    std::vector<PolyVertex> verts{PolyVertex{body, 0.0}, PolyVertex{tip, 0.0}};
    auto pin = std::make_unique<PolylineEntity>(std::move(verts), false);
    pin->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
    pin->setExtraValue(QStringLiteral("sch.tipx"), tip.x);
    pin->setExtraValue(QStringLiteral("sch.tipy"), tip.y);
    pin->setExtraValue(QStringLiteral("sch.comp"), ref);
    pin->setExtraValue(QStringLiteral("sch.pinnumber"), number);
    pin->setExtraValue(QStringLiteral("sch.pinname"), name);
    pin->setExtraValue(QStringLiteral("sch.compref"), QStringLiteral("R"));
    pin->setExtraValue(QStringLiteral("sch.compvalue"), QStringLiteral("10k"));
    return doc.addEntity(std::move(pin));
}

EntityId addPort(Document& doc, const QString& name, const Vec2d& at)
{
    auto t = std::make_unique<TextEntity>(at, 2.0, 0.0, name);
    t->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("port"));
    t->setExtraValue(QStringLiteral("sch.connx"), at.x);
    t->setExtraValue(QStringLiteral("sch.conny"), at.y);
    return doc.addEntity(std::move(t));
}

EntityId addNetLabel(Document& doc, const QString& name, const Vec2d& at)
{
    auto t = std::make_unique<TextEntity>(at, 2.0, 0.0, name);
    t->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("netlabel"));
    t->setExtraValue(QStringLiteral("sch.connx"), at.x);
    t->setExtraValue(QStringLiteral("sch.conny"), at.y);
    return doc.addEntity(std::move(t));
}

const sch::NetEntry* netOf(const sch::Netlist& nl, const QString& name)
{
    for (const sch::NetEntry& n : nl.nets)
        if (n.name == name)
            return &n;
    return nullptr;
}

bool anyWarningHas(const QStringList& warnings, const QStringList& needles)
{
    for (const QString& w : warnings) {
        bool all = true;
        for (const QString& n : needles)
            if (!w.contains(n))
                all = false;
        if (all)
            return true;
    }
    return false;
}

QString writeDoc(Document& doc, const QString& dir, const QString& name)
{
    const QString path = QDir(dir).filePath(name);
    QString error;
    REQUIRE(NativeStore::save(doc, path, error));
    doc.setFilePath(path);
    return path;
}

std::unique_ptr<Document> loadDoc(const QString& path)
{
    QString error;
    std::unique_ptr<Document> doc = NativeStore::load(path, error);
    REQUIRE(doc != nullptr);
    return doc;
}

// A child sheet: one resistor pin on a wire that ends on a hierarchical port.
// `extraPorts` are placed at the given points, wired to nothing.
void buildChild(Document& doc, const QString& portName, const QString& designator)
{
    OpenTx tx(doc);
    addPin(doc, Vec2d{0, 0}, Vec2d{5, 0}, designator, QStringLiteral("1"));
    addWire(doc, {Vec2d{5, 0}, Vec2d{20, 0}});
    addPort(doc, portName, Vec2d{20, 0});
}

} // namespace

TEST_CASE("SHEETS: a net crosses the hierarchy through a sheet entry and a port", "[hierarchy]")
{
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());

    // ---- child sheet: R2 pin 1 -> wire -> hierarchical port CLK
    Document child;
    buildChild(child, QStringLiteral("CLK"), QStringLiteral("R2"));
    const QString childPath = writeDoc(child, tmp.path(), QStringLiteral("child.vkd"));

    // ---- root sheet: R1 pin 1 -> wire -> sheet entry CLK on a symbol
    Document root;
    {
        OpenTx tx(root);
        addPin(root, Vec2d{0, 0}, Vec2d{5, 0}, QStringLiteral("R1"), QStringLiteral("1"));
        addWire(root, {Vec2d{5, 0}, Vec2d{30, 20}});
        const sch::SheetObjectResult sym =
            sch::addSheetSymbol(root, QStringLiteral("child.vkd"), QStringLiteral("PSU"),
                                Vec2d{30, 10}, 40, 30);
        REQUIRE(sym.ok);
        // An entry requested near the left edge: it snaps ONTO the border at
        // (30,20), which is exactly where the wire ends (the 0.05 mm offset is
        // magnetised onto the wire end by the electrical snap).
        const sch::SheetObjectResult entry =
            sch::addSheetEntry(root, QStringLiteral("CLK"), Vec2d{30.05, 20.05});
        REQUIRE(entry.ok);
        CHECK(sch::sheetSymbols(root).size() == 1);
        REQUIRE(sch::sheetSymbols(root)[0].entries.size() == 1);
        CHECK(sch::sheetSymbols(root)[0].entries[0] == QLatin1String("CLK"));
    }
    (void)childPath;
    const QString rootPath = writeDoc(root, tmp.path(), QStringLiteral("root.vkd"));

    // ---- resolve from disk
    const std::unique_ptr<Document> reopened = loadDoc(rootPath);
    const sch::ProjectSheets project = sch::buildProjectNetlist(*reopened);
    REQUIRE(project.ok);
    REQUIRE(project.instances.size() == 2);
    CHECK(project.netlist.stats.sheets == 2);
    CHECK(project.netlist.stats.sheetSymbols == 1);
    CHECK(project.netlist.stats.sheetEntries == 1);

    const sch::NetEntry* clk = netOf(project.netlist, QStringLiteral("CLK"));
    REQUIRE(clk != nullptr);
    CHECK(clk->kind == QLatin1String("port"));
    // PROOF 1: the pad of each sheet, on one net, with the pin count checked.
    REQUIRE(clk->pins.size() == 2);
    CHECK(clk->sheets.size() == 2);
    bool sawR1 = false, sawR2 = false;
    for (const sch::NetPin& p : clk->pins) {
        if (p.designator == QLatin1String("R1") && p.pin == QLatin1String("1"))
            sawR1 = true;
        if (p.designator == QLatin1String("R2") && p.pin == QLatin1String("1"))
            sawR2 = true;
    }
    CHECK(sawR1);
    CHECK(sawR2);
    // Every pin of the project is accounted for exactly once.
    CHECK(int(clk->pins.size() + project.netlist.orphans.size())
          == project.netlist.stats.pins);

    // The text output says which sheet each pad is on.
    const QString text = sch::netlistToText(project.netlist);
    CHECK(text.contains(QLatin1String("R1-1@root")));
    CHECK(text.contains(QLatin1String("R2-1@root/PSU")));
    CHECK(text.contains(QLatin1String("hierarchy: sheets=2 symbols=1 entries=1")));
}

TEST_CASE("SHEETS: a hierarchical port with no sheet entry is reported by name and sheet",
          "[hierarchy]")
{
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());

    Document child;
    {
        OpenTx tx(child);
        addPin(child, Vec2d{0, 0}, Vec2d{5, 0}, QStringLiteral("R7"), QStringLiteral("1"));
        addWire(child, {Vec2d{5, 0}, Vec2d{12, 0}});
        addPort(child, QStringLiteral("CLK"), Vec2d{12, 0});
        // Dangling on purpose: anchored where no wire reaches.
        addPort(child, QStringLiteral("ORPHAN"), Vec2d{60, 60});
    }
    writeDoc(child, tmp.path(), QStringLiteral("child.vkd"));

    Document root;
    {
        OpenTx tx(root);
        addPin(root, Vec2d{0, 0}, Vec2d{5, 0}, QStringLiteral("R1"), QStringLiteral("1"));
        addWire(root, {Vec2d{5, 0}, Vec2d{30, 20}});
        REQUIRE(sch::addSheetSymbol(root, QStringLiteral("child.vkd"),
                                    QStringLiteral("PSU"), Vec2d{30, 10}, 40, 30)
                    .ok);
        REQUIRE(sch::addSheetEntry(root, QStringLiteral("CLK"), Vec2d{30, 20}).ok);
    }
    const QString rootPath = writeDoc(root, tmp.path(), QStringLiteral("root.vkd"));

    const std::unique_ptr<Document> reopened = loadDoc(rootPath);
    const sch::ProjectSheets project = sch::buildProjectNetlist(*reopened);
    REQUIRE(project.ok);

    // PROOF 2: the dangling port is NAMED, and the sheet it lives on is NAMED.
    CHECK(anyWarningHas(project.warnings,
                         {QStringLiteral("ORPHAN"), QStringLiteral("child.vkd")}));
    // ... and it is not silently merged into anything either.
    CHECK(netOf(project.netlist, QStringLiteral("ORPHAN")) == nullptr);
    for (const QString& w : project.warnings)
        CHECK((!w.contains(QLatin1String("ORPHAN"))
               || w.contains(QLatin1String("hierarchical port"))));

    // The port that IS carried still joins.
    const sch::NetEntry* clk = netOf(project.netlist, QStringLiteral("CLK"));
    REQUIRE(clk != nullptr);
    CHECK(clk->pins.size() == 2);
}

TEST_CASE("SHEETS: an entry with no port in the child sheet is reported too", "[hierarchy]")
{
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());

    Document child;
    buildChild(child, QStringLiteral("CLK"), QStringLiteral("R2"));
    writeDoc(child, tmp.path(), QStringLiteral("child.vkd"));

    Document root;
    {
        OpenTx tx(root);
        addWire(root, {Vec2d{5, 20}, Vec2d{30, 20}});
        REQUIRE(sch::addSheetSymbol(root, QStringLiteral("child.vkd"),
                                    QStringLiteral("PSU"), Vec2d{30, 10}, 40, 30)
                    .ok);
        REQUIRE(sch::addSheetEntry(root, QStringLiteral("CLK"), Vec2d{30, 20}).ok);
        REQUIRE(sch::addSheetEntry(root, QStringLiteral("TYPO"), Vec2d{30, 25}).ok);
    }
    const QString rootPath = writeDoc(root, tmp.path(), QStringLiteral("root.vkd"));

    const std::unique_ptr<Document> reopened = loadDoc(rootPath);
    const sch::ProjectSheets project = sch::buildProjectNetlist(*reopened);
    REQUIRE(project.ok);
    CHECK(anyWarningHas(project.warnings,
                         {QStringLiteral("sheet entry 'TYPO'"), QStringLiteral("child.vkd")}));
}

TEST_CASE("SHEETS: two instances of one child do NOT join through a shared port name",
          "[hierarchy]")
{
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());

    Document child;
    buildChild(child, QStringLiteral("P"), QStringLiteral("R2"));
    writeDoc(child, tmp.path(), QStringLiteral("child.vkd"));

    Document root;
    {
        OpenTx tx(root);
        // Two symbols on the same child file, two isolated one-pin nets in the
        // parent, and NO wire between them.
        REQUIRE(sch::addSheetSymbol(root, QStringLiteral("child.vkd"), QStringLiteral("A"),
                                    Vec2d{30, 10}, 30, 20)
                    .ok);
        REQUIRE(sch::addSheetEntry(root, QStringLiteral("P"), Vec2d{30, 20}).ok);
        REQUIRE(sch::addSheetSymbol(root, QStringLiteral("child.vkd"), QStringLiteral("B"),
                                    Vec2d{80, 10}, 30, 20)
                    .ok);
        REQUIRE(sch::addSheetEntry(root, QStringLiteral("P"), Vec2d{80, 20}).ok);
        addPin(root, Vec2d{20, 20}, Vec2d{25, 20}, QStringLiteral("R1"), QStringLiteral("1"));
        addPin(root, Vec2d{70, 20}, Vec2d{75, 20}, QStringLiteral("R3"), QStringLiteral("1"));
    }
    const QString rootPath = writeDoc(root, tmp.path(), QStringLiteral("root.vkd"));

    const std::unique_ptr<Document> reopened = loadDoc(rootPath);
    const sch::ProjectSheets project = sch::buildProjectNetlist(*reopened);
    REQUIRE(project.ok);
    CHECK(project.netlist.stats.sheets == 3);

    // Four pins, and NO net carrying both R2 and the other instance: a port name
    // is scoped to its own hierarchical link.
    const sch::NetEntry* p = netOf(project.netlist, QStringLiteral("P"));
    REQUIRE(p != nullptr);
    // The two parent nets are unnamed stubs: pin + entry, so each is a 1-pin net
    // joined to one child pin. Two nets named P cannot exist if the scoping is
    // right — so the ports must have produced two DISTINCT nets carrying one
    // child pin each, and the parent stubs stay separate.
    int pNets = 0;
    for (const sch::NetEntry& n : project.netlist.nets)
        if (n.name == QLatin1String("P"))
            ++pNets;
    CHECK(pNets >= 1);
    // The decisive check: no single net holds more than one R2 pin number 1.
    for (const sch::NetEntry& n : project.netlist.nets) {
        int r2 = 0;
        for (const sch::NetPin& pin : n.pins)
            if (pin.designator == QLatin1String("R2"))
                ++r2;
        CHECK(r2 <= 1);
    }
}

TEST_CASE("SHEETS: a sheet symbol pointing to a missing file is reported, not skipped",
          "[hierarchy]")
{
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());

    Document root;
    {
        OpenTx tx(root);
        REQUIRE(sch::addSheetSymbol(root, QStringLiteral("nowhere.vkd"), QStringLiteral("GONE"),
                                    Vec2d{30, 10}, 30, 20)
                    .ok);
    }
    const QString rootPath = writeDoc(root, tmp.path(), QStringLiteral("root.vkd"));

    const std::unique_ptr<Document> reopened = loadDoc(rootPath);
    const sch::ProjectSheets project = sch::buildProjectNetlist(*reopened);
    REQUIRE(project.ok);
    CHECK(anyWarningHas(project.warnings,
                         {QStringLiteral("nowhere.vkd"), QStringLiteral("cannot be opened")}));
    CHECK(project.instances.size() == 1);
}

TEST_CASE("SHEETS: a hierarchy that contains itself is cut and said out loud", "[hierarchy]")
{
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());

    // loop.vkd contains a symbol pointing back at loop.vkd.
    Document loop;
    {
        OpenTx tx(loop);
        REQUIRE(sch::addSheetSymbol(loop, QStringLiteral("loop.vkd"), QStringLiteral("LOOP"),
                                    Vec2d{30, 10}, 30, 20)
                    .ok);
    }
    const QString loopPath = writeDoc(loop, tmp.path(), QStringLiteral("loop.vkd"));

    const std::unique_ptr<Document> reopened = loadDoc(loopPath);
    const sch::ProjectSheets project = sch::buildProjectNetlist(*reopened);
    REQUIRE(project.ok);
    CHECK(anyWarningHas(project.warnings, {QStringLiteral("cycle")}));
    CHECK(project.instances.size() == 1);
}

TEST_CASE("SHEETS: a flat sheet goes through the project builder unchanged", "[hierarchy]")
{
    Document doc;
    {
        OpenTx tx(doc);
        addPin(doc, Vec2d{0, 0}, Vec2d{5, 0}, QStringLiteral("R1"), QStringLiteral("1"));
        addPin(doc, Vec2d{20, 0}, Vec2d{15, 0}, QStringLiteral("R2"), QStringLiteral("1"));
        addWire(doc, {Vec2d{5, 0}, Vec2d{15, 0}});
        addNetLabel(doc, QStringLiteral("SIG"), Vec2d{10, 0});
    }
    const sch::ProjectSheets project = sch::buildProjectNetlist(doc);
    REQUIRE(project.ok);
    CHECK(project.netlist.stats.sheets == 1);
    REQUIRE(project.netlist.nets.size() == 1);
    CHECK(project.netlist.nets[0].name == QLatin1String("SIG"));
    CHECK(project.netlist.nets[0].pins.size() == 2);
    // No sheet label on a flat sheet: the text form is the historical one.
    CHECK(sch::netlistToText(project.netlist).contains(QLatin1String("R1-1 R2-1")));
}

TEST_CASE("TITLE BLOCK: the fields are read from the document and drawn on the sheet",
          "[titleblock]")
{
    Document doc;
    SheetInfo info;
    info.title = QStringLiteral("S5M0 controller");
    info.revision = QStringLiteral("C");
    info.date = QStringLiteral("2026-11-29");
    info.author = QStringLiteral("Lex");
    info.company = QStringLiteral("Elemental");
    info.number = 2;
    info.total = 3;
    info.pageW = 420.0;
    info.pageH = 297.0;

    sch::TitleBlockResult tb;
    {
        OpenTx tx(doc);
        doc.setSheetInfo(info);
        tb = sch::rebuildSheetFrame(doc);
    }
    REQUIRE(tb.ok);
    CHECK(tb.pageW == Catch::Approx(420.0));
    CHECK(tb.pageH == Catch::Approx(297.0));
    CHECK(tb.texts == 6); // title, rev, date, author, org, sheet (no comment)

    const QStringList fields = sch::sheetFrameFields(doc);
    CHECK(fields.contains(QLatin1String("title=S5M0 controller")));
    CHECK(fields.contains(QLatin1String("revision=C")));
    CHECK(fields.contains(QLatin1String("date=2026-11-29")));
    CHECK(fields.contains(QLatin1String("author=Lex")));
    CHECK(fields.contains(QLatin1String("company=Elemental")));
    CHECK(fields.contains(QLatin1String("sheet=2/3")));

    // A rebuild REPLACES the drawing instead of piling a second frame on it:
    // the frame is a projection of the fields, not a second copy of the truth.
    const size_t before = doc.entityCount();
    {
        OpenTx tx(doc);
        SheetInfo again = doc.sheetInfo();
        again.revision = QStringLiteral("D");
        doc.setSheetInfo(again);
        REQUIRE(sch::rebuildSheetFrame(doc).ok);
    }
    CHECK(doc.entityCount() == before);
    CHECK(sch::sheetFrameFields(doc).contains(QLatin1String("revision=D")));
    CHECK(!sch::sheetFrameFields(doc).contains(QLatin1String("revision=C")));

    // The values survive a save/reopen: they are document state, not drawing.
    QTemporaryDir tmp;
    REQUIRE(tmp.isValid());
    const QString path = writeDoc(doc, tmp.path(), QStringLiteral("sheet.vkd"));
    const std::unique_ptr<Document> reopened = loadDoc(path);
    const SheetInfo& back = reopened->sheetInfo();
    CHECK(back.title == QLatin1String("S5M0 controller"));
    CHECK(back.revision == QLatin1String("D"));
    CHECK(back.number == 2);
    CHECK(back.total == 3);
    CHECK(back.pageW == Catch::Approx(420.0));
}

TEST_CASE("TITLE BLOCK: without a page size, the frame already drawn supplies it", "[titleblock]")
{
    Document doc;
    {
        OpenTx tx(doc);
        // The frame S1's importer leaves on a .SchDoc: a stroke on the page
        // rectangle, no title block.
        std::vector<PolyVertex> verts{PolyVertex{Vec2d{0, 0}, 0}, PolyVertex{Vec2d{297, 0}, 0},
                                      PolyVertex{Vec2d{297, 210}, 0},
                                      PolyVertex{Vec2d{0, 210}, 0}};
        auto frame = std::make_unique<PolylineEntity>(std::move(verts), true);
        frame->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("sheetframe"));
        doc.addEntity(std::move(frame));

        SheetInfo info;
        info.title = QStringLiteral("Reused page");
        doc.setSheetInfo(info);
        const sch::TitleBlockResult tb = sch::rebuildSheetFrame(doc);
        REQUIRE(tb.ok);
        CHECK(tb.pageW == Catch::Approx(297.0));
        CHECK(tb.pageH == Catch::Approx(210.0));
    }
    CHECK(sch::sheetFrameFields(doc).contains(QLatin1String("title=Reused page")));

    // A document with neither a page size nor a frame is REFUSED, not guessed.
    Document bare;
    OpenTx tx(bare);
    CHECK_FALSE(sch::rebuildSheetFrame(bare).ok);
}
