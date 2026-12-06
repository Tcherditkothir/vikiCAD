// LIB-13 — the library browser's model, proved without a widget.
//
// The panel is a thin renderer of io::LibraryIndexModel: these cases build
// HAND-MADE symbol/footprint libraries (no share/ dependency, no GUI) to assert
// the three claims the panel makes:
//   (a) the two halves are counted and sorted by name;
//   (b) the incremental filter is case-insensitive over name AND description,
//       preserves source order, and an empty needle keeps everything;
//   (c) the trio is resolved BY NAME in both directions, and a missing leg is
//       NAMED (never silently shown as an empty row).
// A final case scans the REAL compiled-in library and pins the shipped
// population (5 symbols, 2 footprints) and the R/R_0603 link.

#include <catch2/catch_test_macros.hpp>

#include <QJsonArray>
#include <QJsonObject>

#include "io/LibraryIndex.h"

using namespace viki;

namespace {

sch::SymbolEntry symbol(const QString& name, const QString& fp, const QString& desc = {})
{
    sch::SymbolEntry e;
    e.name = name;
    e.footprint = fp;
    e.description = desc.isEmpty() ? name : desc;
    e.prefix = name.left(1);
    e.value = QStringLiteral("val-%1").arg(name);
    return e;
}

pcb::FootprintEntry footprint(const QString& name, const QString& sym, const QString& model,
                              const QString& desc = {})
{
    pcb::FootprintEntry e;
    e.name = name;
    e.symbol = sym;
    e.model3d = model;
    e.description = desc.isEmpty() ? name : desc;
    e.prefix = name.left(1);
    return e;
}

int countKind(const QVector<io::LibraryRow>& rows, io::LibraryKind kind)
{
    int n = 0;
    for (const io::LibraryRow& r : rows)
        if (r.kind == kind)
            ++n;
    return n;
}

bool hasLeg(const io::Trio& t, io::LibraryKind kind, const QString& name, bool present)
{
    for (const io::TrioLeg& l : t.legs)
        if (l.kind == kind && l.name == name && l.present == present)
            return true;
    return false;
}

} // namespace

TEST_CASE("library index counts both halves and sorts by name", "[lib][index]")
{
    sch::SymbolLibrary syms;
    syms.entries = {symbol(QStringLiteral("ZED"), QStringLiteral("FP1")),
                    symbol(QStringLiteral("alpha"), QStringLiteral("FP1")),
                    symbol(QStringLiteral("R"), QStringLiteral("R_0603"))};
    pcb::FootprintLibrary fps;
    fps.entries = {footprint(QStringLiteral("SOT23"), QStringLiteral("Q"), QStringLiteral("M2")),
                   footprint(QStringLiteral("R_0603"), QStringLiteral("R"), QStringLiteral("M1"))};

    const io::LibraryIndexModel m = io::buildLibraryIndex(syms, fps);
    REQUIRE(m.count() == 5);
    REQUIRE(m.symbols.size() == 3);
    REQUIRE(m.footprints.size() == 2);
    CHECK(m.symbols[0].name == QStringLiteral("R"));
    CHECK(m.symbols[1].name == QStringLiteral("ZED"));
    CHECK(m.symbols[2].name == QStringLiteral("alpha")); // 'Z' < 'a' in code point order
    CHECK(m.footprints[0].name == QStringLiteral("R_0603"));
    CHECK(m.footprints[1].name == QStringLiteral("SOT23"));
}

TEST_CASE("library filter is incremental, case-insensitive and preserves order", "[lib][index]")
{
    sch::SymbolLibrary syms;
    syms.entries = {symbol(QStringLiteral("CAP"), {}, QStringLiteral("two plates")),
                    symbol(QStringLiteral("R"), {}, QStringLiteral("Resistor, IEC rectangle")),
                    symbol(QStringLiteral("LED"), {}, QStringLiteral("diode"))};
    pcb::FootprintLibrary fps;
    fps.entries = {footprint(QStringLiteral("R_0603"),
                             {},
                             {},
                             QStringLiteral("resistor 0603"))};
    const io::LibraryIndexModel m = io::buildLibraryIndex(syms, fps);

    CHECK(m.filtered(QString()).size() == 4);
    const QVector<io::LibraryRow> rs = m.filtered(QStringLiteral("res"));
    REQUIRE(rs.size() == 2);
    CHECK(rs[0].name == QStringLiteral("R"));      // description hit
    CHECK(rs[1].name == QStringLiteral("R_0603")); // footprint after symbols
    CHECK(countKind(rs, io::LibraryKind::Symbol) == 1);
    CHECK(countKind(rs, io::LibraryKind::Footprint) == 1);
    CHECK(m.filtered(QStringLiteral("LED")).size() == 1);
    CHECK(m.filtered(QStringLiteral("two PLATES")).size() == 1); // needle touches description
    CHECK(m.filtered(QStringLiteral("zzz")).isEmpty());
}

TEST_CASE("trio resolves both directions by canonical name", "[lib][index]")
{
    sch::SymbolLibrary syms;
    syms.entries = {symbol(QStringLiteral("R"), QString())}; // states no link (like shipped R)
    pcb::FootprintLibrary fps;
    fps.entries = {footprint(QStringLiteral("R_0603"), QStringLiteral("R"),
                             QStringLiteral("R_0603_3D"))};
    const io::LibraryIndexModel m = io::buildLibraryIndex(syms, fps);

    // Symbol -> footprint is recovered from the footprint that names it.
    const io::Trio fromSym = m.trio(QStringLiteral("symbol"), QStringLiteral("r"));
    CHECK(fromSym.complete());
    CHECK(fromSym.legs.size() == 3);
    CHECK(hasLeg(fromSym, io::LibraryKind::Symbol, QStringLiteral("R"), true));
    CHECK(hasLeg(fromSym, io::LibraryKind::Footprint, QStringLiteral("R_0603"), true));
    CHECK(hasLeg(fromSym, io::LibraryKind::Model3d, QStringLiteral("R_0603_3D"), false));

    // Footprint -> symbol, directly from its own link.
    const io::Trio fromFp = m.trio(QStringLiteral("footprint"), QStringLiteral("R_0603"));
    CHECK(hasLeg(fromFp, io::LibraryKind::Symbol, QStringLiteral("R"), true));
    CHECK(hasLeg(fromFp, io::LibraryKind::Model3d, QStringLiteral("R_0603_3D"), false));
    CHECK_FALSE(fromFp.missing.isEmpty());
}

TEST_CASE("trio names a missing leg instead of inventing one", "[lib][index]")
{
    sch::SymbolLibrary syms;
    syms.entries = {symbol(QStringLiteral("U"), QStringLiteral("NO_SUCH_FP"))};
    pcb::FootprintLibrary fps;
    fps.entries = {footprint(QStringLiteral("FP"), {}, QStringLiteral("NO_SUCH_MODEL"))};
    const io::LibraryIndexModel m = io::buildLibraryIndex(syms, fps);

    const io::Trio t = m.trio(QStringLiteral("symbol"), QStringLiteral("U"));
    CHECK_FALSE(t.complete());
    CHECK(m.trio(QStringLiteral("symbol"), QStringLiteral("ABSENT")).complete() == false);
    CHECK(t.missing.size() == 1);
    CHECK(t.missing.front().contains(QStringLiteral("NO_SUCH_FP")));
    CHECK(hasLeg(t, io::LibraryKind::Footprint, QStringLiteral("NO_SUCH_FP"), false));

    const io::Trio orphan = m.trio(QStringLiteral("model3d"), QStringLiteral("UNREFERENCED"));
    CHECK_FALSE(orphan.complete());
}

TEST_CASE("stateJson publishes counts, symbols, footprints, selected and trio", "[lib][index]")
{
    sch::SymbolLibrary syms;
    syms.entries = {symbol(QStringLiteral("R"), QStringLiteral("R_0603"))};
    pcb::FootprintLibrary fps;
    fps.entries = {footprint(QStringLiteral("R_0603"), QStringLiteral("R"), QStringLiteral("M"))};
    const io::LibraryIndexModel m = io::buildLibraryIndex(syms, fps);

    const QJsonObject s = m.stateJson(QStringLiteral("r"), QStringLiteral("symbol"),
                                      QStringLiteral("R"));
    CHECK(s.value(QStringLiteral("count")).toInt() == 2);
    CHECK(s.value(QStringLiteral("symbols")).toArray().size() == 1);
    CHECK(s.value(QStringLiteral("footprints")).toArray().size() == 1);
    CHECK(s.value(QStringLiteral("visible")).toArray().size() == 2);
    const QJsonObject sel = s.value(QStringLiteral("selected")).toObject();
    CHECK(sel.value(QStringLiteral("kind")).toString() == QStringLiteral("symbol"));
    CHECK(sel.value(QStringLiteral("name")).toString() == QStringLiteral("R"));
    const QJsonObject trio = s.value(QStringLiteral("trio")).toObject();
    CHECK(trio.value(QStringLiteral("legs")).toArray().size() == 3);
}

TEST_CASE("the compiled-in library holds seven symbols and five footprints", "[lib][index][share]")
{
    const io::LibraryIndexModel m = io::scanLibraryIndex();
    REQUIRE(m.symbols.size() == 7);
    REQUIRE(m.footprints.size() == 5);
    CHECK(m.count() == 12);
    // The five generated entries plus the two real component symbols. The
    // SnapEDA connector ships no symbol: that absence is NAMED, never invented.
    const QStringList sn = {QStringLiteral("C"), QStringLiteral("CONN2"), QStringLiteral("LED"),
                            QStringLiteral("R"), QStringLiteral("REG3"),
                            QStringLiteral("524265-E"), QStringLiteral("B2B-XH-AM_LF__SN_")};
    for (const QString& n : sn)
        CHECK(m.filtered(n).size() >= 1);
    const QStringList fn = {QStringLiteral("R_0603"), QStringLiteral("SOT23"),
                            QStringLiteral("524265E"), QStringLiteral("B2BXHAMLFSN"),
                            QStringLiteral("SM02B-SRSS-TB_LF__SN_")};
    for (const QString& n : fn)
        CHECK(m.filtered(n).size() == 1);
    const io::Trio t = m.trio(QStringLiteral("symbol"), QStringLiteral("R"));
    CHECK(hasLeg(t, io::LibraryKind::Footprint, QStringLiteral("R_0603"), true));

    // The two complete real trios resolve by name in both directions, and
    // their STEP bodies are present beside share/3d/ (LIB-15).
    const io::Trio b2b = m.trio(QStringLiteral("symbol"), QStringLiteral("B2B-XH-AM_LF__SN_"));
    CHECK(hasLeg(b2b, io::LibraryKind::Footprint, QStringLiteral("B2BXHAMLFSN"), true));
    CHECK(hasLeg(b2b, io::LibraryKind::Model3d, QStringLiteral("B2BXHAMLFSN_B2B-XH-AM_LF__SN_"), true));
    const io::Trio div = m.trio(QStringLiteral("footprint"), QStringLiteral("524265E"));
    CHECK(hasLeg(div, io::LibraryKind::Symbol, QStringLiteral("524265-E"), true));
    CHECK(hasLeg(div, io::LibraryKind::Model3d, QStringLiteral("524265E_524265-E"), true));
    // The footprint-only package stays footprint-only: no symbol is fabricated.
    const io::Trio smd = m.trio(QStringLiteral("footprint"), QStringLiteral("SM02B-SRSS-TB_LF__SN_"));
    CHECK(hasLeg(smd, io::LibraryKind::Symbol, QString(), false));
    CHECK(hasLeg(smd, io::LibraryKind::Model3d,
                 QStringLiteral("SM02B-SRSS-TB_LF__SN__SM02B-SRSS-TB_LF__SN_"), true));
}
