#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include "cmd/CommandProcessor.h"
#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/QueryJson.h"
#include "pcb/CrossSelect.h"
#include "pcb/FootprintLib.h"
#include "pcb/LayerTable.h"
#include "sch/SymbolLib.h"

// LIB-1 — the NATIVE footprint library and the commands that use it.
//
// A footprint is a BlockDef in a .vkd of share/footprints (the twin of
// share/symbols, sch/SymbolLib.h); its pads are the entities the .PcbDoc
// importer already writes, built by pcb::padGeometry; its metadata lives in
// the block's own tag bag (BlockDef::meta). The index adds THE TRIO LINK —
// symbol ↔ footprint ↔ 3D model by canonical name — and nothing else.
//
// Measured facts locked here:
//  * the shipped library resolves R_0603 and SOT23, with height, courtyard and
//    the trio link, and the INDEX AGREES WITH THE FILES;
//  * R_0603's two pads sit on a 1.65 mm pitch, 0.80 × 0.95 mm, on the top
//    copper; SOT23's three pads on a 0.95 mm lead pitch;
//  * FOOTPRINT R_0603 100,50 pours 2 pads at the expected absolute positions,
//    tagged pcb.comp/pcb.pad like an imported board, and ONE undo takes the
//    whole pour back;
//  * rotation and mirror move the pads exactly as the placement transform says;
//  * the designator auto-numbers per prefix and is overridable;
//  * a footprint read back from its .vkd has the same digest, and a saved board
//    carrying a poured part survives save/reopen;
//  * an unknown name is refused and pours nothing.

using namespace viki;
using Catch::Approx;

namespace {

struct Rig {
    Document doc;
    SelectionSet selection;
    CommandContext ctx{doc, selection};
    CommandProcessor processor{ctx};
    Rig() { registerBuiltinCommands(processor); }

    CommandProcessor::Result run(const QString& s) { return processor.submit(s, true); }
    QStringList messages() const
    {
        QStringList out;
        for (const QString& m : ctx.messages())
            out << m;
        return out;
    }
    QString joinedMessages() const { return messages().join(QLatin1Char('\n')); }
};

const pcb::FootprintPad* padByDesignator(const std::vector<pcb::FootprintPad>& pads,
                                         const QString& n)
{
    for (const pcb::FootprintPad& p : pads)
        if (p.designator == n)
            return &p;
    return nullptr;
}

// The pads of the OPEN document, in the frame of the board: this is what a
// consumer (Connectivity, DRC, Gerber) sees after a pour, not what the library
// said.
std::vector<pcb::FootprintPad> boardPads(const Document& doc, const QString& ref)
{
    std::vector<pcb::FootprintPad> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (!ref.isEmpty()
            && e->extra().value(QStringLiteral("pcb.comp")).toString() != ref)
            continue;
        pcb::PadFrame f;
        if (!pcb::padFrame(*e, f))
            continue;
        pcb::FootprintPad p;
        p.designator = e->extra().value(QStringLiteral("pcb.pad")).toString();
        p.centre = f.centre;
        p.rotationDeg = f.rotation * 180.0 / M_PI;
        p.shape = f.shape;
        p.size = f.size;
        p.layer = f.altiumLayer;
        out.push_back(std::move(p));
    }
    std::sort(out.begin(), out.end(),
              [](const pcb::FootprintPad& a, const pcb::FootprintPad& b) {
                  return a.designator < b.designator;
              });
    return out;
}

} // namespace

TEST_CASE("footprint: the shipped library resolves R_0603 and SOT23 with their trio link")
{
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    REQUIRE(lib.entries.size() >= 2);
    for (const QString& w : lib.warnings)
        INFO("warning: " << w.toStdString());

    const QStringList wanted{"R_0603", "SOT23"};
    for (const QString& name : wanted) {
        const pcb::FootprintEntry* e = pcb::findFootprint(lib, name);
        INFO("missing footprint: " << name.toStdString());
        REQUIRE(e != nullptr);
        REQUIRE_FALSE(e->file.isEmpty());
        REQUIRE(QFile::exists(e->file));
        // The trio link is what this library ADDS: a name, not a path.
        CHECK_FALSE(e->symbol.isEmpty());
        CHECK_FALSE(e->model3d.isEmpty());
        CHECK(e->heightMm > 0.0);
        CHECK(e->courtyardW > 0.0);
        CHECK(e->courtyardH > 0.0);
        CHECK(e->referenceLayer == 1);
    }

    const pcb::FootprintEntry* r = pcb::findFootprint(lib, QStringLiteral("R_0603"));
    CHECK(r->symbol == QLatin1String("R"));
    CHECK(r->model3d == QLatin1String("R_0603_3D"));
    CHECK(r->prefix == QLatin1String("R"));
    CHECK(r->heightMm == Approx(0.5).margin(1e-9));
    CHECK(r->courtyardW == Approx(3.10).margin(1e-9));
    CHECK(r->courtyardH == Approx(1.60).margin(1e-9));

    // The trio link is a NAME that resolves in the OTHER library — that is the
    // whole point of writing it down. A name that resolves nowhere would be a
    // comment, not a link.
    const sch::SymbolLibrary symbols = sch::scanSymbolLibrary();
    // LIB-15: the two generated entries have a full trio. The three real
    // packages add two complete trios and ONE footprint-only package (SnapEDA
    // shipped no symbol). That absence is a named fact, not a hole to invent:
    // the one permitted symbol-less entry is listed here by name.
    const sch::SymbolEntry* b2b = sch::findSymbol(symbols, QStringLiteral("B2B-XH-AM_LF__SN_"));
    const sch::SymbolEntry* div = sch::findSymbol(symbols, QStringLiteral("524265-E"));
    REQUIRE(b2b != nullptr);
    REQUIRE(div != nullptr);
    for (const pcb::FootprintEntry& e : lib.entries) {
        INFO("footprint " << e.name.toStdString() << " names symbol "
                          << e.symbol.toStdString());
        if (e.name == QLatin1String("SM02B-SRSS-TB_LF__SN_")) {
            CHECK(e.symbol.isEmpty()); // named absence, no symbol fabricated
            continue;
        }
        REQUIRE_FALSE(e.symbol.isEmpty());
        CHECK(sch::findSymbol(symbols, e.symbol) != nullptr);
    }

    const pcb::FootprintEntry* s = pcb::findFootprint(lib, QStringLiteral("SOT23"));
    CHECK(s->symbol == QLatin1String("REG3")); // two leads on one side, one on the other
    CHECK(s->model3d == QLatin1String("SOT23_3D"));
    CHECK(s->heightMm == Approx(1.10).margin(1e-9));
}

TEST_CASE("footprint: the index agrees with the .vkd files it describes")
{
    // The index is GENERATED (tools/footprints-gen.cpp reads each file back and
    // builds the entry from it), so this test is the check that the shipped
    // pair is coherent: every name/pad the index states is in the document, and
    // every document block has an entry. Two sources of truth would show here.
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();

    QFile indexFile(QDir(QFileInfo(lib.entries.front().file).absolutePath())
                        .filePath(QStringLiteral("index.json")));
    REQUIRE(indexFile.open(QIODevice::ReadOnly));
    QJsonParseError err{};
    const QJsonObject index = QJsonDocument::fromJson(indexFile.readAll(), &err).object();
    indexFile.close();
    REQUIRE(err.error == QJsonParseError::NoError);
    CHECK(index.value(QStringLiteral("generator")).toString().contains(
        QLatin1String("do not edit by hand")));

    const QJsonArray foots = index.value(QStringLiteral("footprints")).toArray();
    REQUIRE(foots.size() >= 2);
    for (const QJsonValue& v : foots) {
        const QJsonObject o = v.toObject();
        const QString name = o.value(QStringLiteral("name")).toString();
        const pcb::FootprintEntry* e = pcb::findFootprint(lib, name);
        INFO("index names a footprint the library does not resolve: " << name.toStdString());
        REQUIRE(e != nullptr);

        const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
        REQUIRE(def.ok);
        // The pads: same count, same designators, same geometry as the entry.
        const QJsonArray pads = o.value(QStringLiteral("pads")).toArray();
        REQUIRE(int(pads.size()) == int(def.pads.size()));
        for (const QJsonValue& pv : pads) {
            const QJsonObject po = pv.toObject();
            const pcb::FootprintPad* pad =
                padByDesignator(def.pads, po.value(QStringLiteral("designator")).toString());
            REQUIRE(pad != nullptr);
            CHECK(pad->centre.x == Approx(po.value(QStringLiteral("centre")).toArray().at(0)
                                              .toDouble()).margin(1e-6));
            CHECK(pad->centre.y == Approx(po.value(QStringLiteral("centre")).toArray().at(1)
                                              .toDouble()).margin(1e-6));
            CHECK(pad->size.w == Approx(po.value(QStringLiteral("size")).toArray().at(0)
                                            .toDouble()).margin(1e-6));
            CHECK(pad->size.h == Approx(po.value(QStringLiteral("size")).toArray().at(1)
                                            .toDouble()).margin(1e-6));
        }
        // The trio table repeats the entry's link — the same names, or the two
        // halves of the index contradict each other.
        bool inTrio = false;
        for (const QJsonValue& tv : index.value(QStringLiteral("trio")).toArray()) {
            const QJsonObject t = tv.toObject();
            if (t.value(QStringLiteral("component")).toString() != name)
                continue;
            inTrio = true;
            CHECK(t.value(QStringLiteral("symbol")).toString() == e->symbol);
            CHECK(t.value(QStringLiteral("footprint")).toString() == name);
            CHECK(t.value(QStringLiteral("model3d")).toString() == e->model3d);
        }
        CHECK(inTrio);
    }
}

TEST_CASE("footprint: R_0603 carries two 0.80 x 0.95 pads on a 1.65 mm pitch")
{
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    const pcb::FootprintEntry* e = pcb::findFootprint(lib, QStringLiteral("R_0603"));
    REQUIRE(e != nullptr);
    const pcb::FootprintDefinition def = pcb::loadFootprint(*e);
    REQUIRE(def.ok);
    INFO(def.error.toStdString());
    REQUIRE(def.pads.size() == 2);

    const pcb::FootprintPad* p1 = padByDesignator(def.pads, QStringLiteral("1"));
    const pcb::FootprintPad* p2 = padByDesignator(def.pads, QStringLiteral("2"));
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);
    CHECK(p1->centre.x == Approx(-0.825).margin(1e-9));
    CHECK(p2->centre.x == Approx(0.825).margin(1e-9));
    CHECK(p1->centre.y == Approx(0.0).margin(1e-9));
    // The pitch, measured between the pads (not read from a comment).
    CHECK(std::hypot(p2->centre.x - p1->centre.x, p2->centre.y - p1->centre.y)
          == Approx(1.65).margin(1e-9));
    CHECK(p1->size.w == Approx(0.80).margin(1e-9));
    CHECK(p1->size.h == Approx(0.95).margin(1e-9));
    CHECK(p1->shape == pcb::PadShape::Rect);
    CHECK(p1->layer == 1);
    CHECK(def.basePoint.x == Approx(0.0).margin(1e-9));
    CHECK(def.basePoint.y == Approx(0.0).margin(1e-9));
    // The silkscreen is part of the same block: pads alone would be 2 entities.
    CHECK(def.entities > int(def.pads.size()));
}

TEST_CASE("footprint: SOT23 carries three pads on a 0.95 mm lead pitch")
{
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    const pcb::FootprintDefinition def =
        pcb::loadFootprint(*pcb::findFootprint(lib, QStringLiteral("SOT23")));
    REQUIRE(def.ok);
    REQUIRE(def.pads.size() == 3);
    const pcb::FootprintPad* p1 = padByDesignator(def.pads, QStringLiteral("1"));
    const pcb::FootprintPad* p2 = padByDesignator(def.pads, QStringLiteral("2"));
    const pcb::FootprintPad* p3 = padByDesignator(def.pads, QStringLiteral("3"));
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);
    REQUIRE(p3 != nullptr);
    CHECK(p1->size.w == Approx(0.60).margin(1e-9));
    CHECK(p1->size.h == Approx(0.70).margin(1e-9));
    // Two leads on one side, one on the other: 2 x 0.95 = 1.90 mm apart in y.
    CHECK(std::fabs(p1->centre.y - p2->centre.y) == Approx(1.90).margin(1e-9));
    CHECK(std::fabs(p3->centre.x - p1->centre.x) == Approx(2.20).margin(1e-9));
}

TEST_CASE("footprint: FOOTPRINT pours the pads at the expected positions, one UNDO takes it back")
{
    Rig rig;
    const QString digestBefore = queryjson::documentDigest(rig.doc);

    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 100,50")).ok);
    const QString text = rig.joinedMessages();
    CHECK(text.contains(QLatin1String("designator=R1")));
    CHECK(text.contains(QLatin1String("pads=2")));

    const std::vector<pcb::FootprintPad> pads = boardPads(rig.doc, QStringLiteral("R1"));
    REQUIRE(pads.size() == 2);
    const pcb::FootprintPad* p1 = padByDesignator(pads, QStringLiteral("1"));
    const pcb::FootprintPad* p2 = padByDesignator(pads, QStringLiteral("2"));
    REQUIRE(p1 != nullptr);
    REQUIRE(p2 != nullptr);
    // Library pad 1 at x = -0.825, placed at 100 → 99.175.
    CHECK(p1->centre.x == Approx(99.175).margin(1e-9));
    CHECK(p1->centre.y == Approx(50.0).margin(1e-9));
    CHECK(p2->centre.x == Approx(100.825).margin(1e-9));
    // The card's proof, measured on the BOARD: the pad-to-pad distance in mm.
    CHECK(std::hypot(p2->centre.x - p1->centre.x, p2->centre.y - p1->centre.y)
          == Approx(1.65).margin(1e-9));

    // The part is a normal board component: a SET of entities tagged pcb.comp.
    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(rig.doc);
    REQUIRE(comps.size() == 1);
    CHECK(comps.front().ref == QLatin1String("R1"));
    CHECK(comps.front().pads == 2);
    CHECK(comps.front().anchor.x == Approx(100.0).margin(1e-9));
    CHECK(comps.front().anchor.y == Approx(50.0).margin(1e-9));

    // One transaction, one undo.
    CHECK(rig.doc.canUndo());
    rig.doc.undo();
    CHECK(queryjson::documentDigest(rig.doc) == digestBefore);
}

TEST_CASE("footprint: the designator auto-numbers per prefix and is overridable")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 0,0")).ok);
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 10,0")).ok);
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 20,0 0 NONE R7")).ok); // explicit wins
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT SOT23 30,0")).ok);           // its own prefix

    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(rig.doc);
    QStringList refs;
    for (const pcb::BoardComponent& c : comps)
        refs << c.ref;
    refs.sort();
    CHECK(refs == QStringList{"Q1", "R1", "R2", "R7"});
}

TEST_CASE("footprint: rotation and mirror move the pads as the transform says")
{
    Rig rig;
    // R_0603 pad 1 at (-0.825, 0).
    //   A: rotation 90  → (0, -0.825) then +(50,50) = (50, 49.175)
    //   B: mirror X     → (-0.825, 0)   then +(50,40) = (49.175, 40)  (y negated, y0 = 0)
    //   C: mirror Y     → (+0.825, 0)   then +(50,30) = (50.825, 30)
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 50,50 90 NONE RA")).ok);
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 50,40 0 X RB")).ok);
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 50,30 0 Y RC")).ok);

    const auto pad1 = [&rig](const QString& ref, const QString& pad) {
        const std::vector<pcb::FootprintPad> pads = boardPads(rig.doc, ref);
        const pcb::FootprintPad* p = padByDesignator(pads, pad);
        REQUIRE(p != nullptr);
        return p->centre;
    };
    const Vec2d a = pad1(QStringLiteral("RA"), QStringLiteral("1"));
    CHECK(a.x == Approx(50.0).margin(1e-9));
    CHECK(a.y == Approx(49.175).margin(1e-9));

    const Vec2d b = pad1(QStringLiteral("RB"), QStringLiteral("1"));
    CHECK(b.x == Approx(49.175).margin(1e-9));
    CHECK(b.y == Approx(40.0).margin(1e-9));

    const Vec2d c = pad1(QStringLiteral("RC"), QStringLiteral("1"));
    CHECK(c.x == Approx(50.825).margin(1e-9));
    CHECK(c.y == Approx(30.0).margin(1e-9));
}

TEST_CASE("footprint: FOOTLIB lists the library, names one footprint and states the trio")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("FOOTLIB")).ok);
    const QString list = rig.joinedMessages();
    CHECK(list.contains(QLatin1String("footprint library:")));
    CHECK(list.contains(QLatin1String("footprint R_0603")));
    CHECK(list.contains(QLatin1String("height=0.500")));
    CHECK(list.contains(QLatin1String("courtyard=3.100x1.600")));
    CHECK(list.contains(QLatin1String("trio R_0603: symbol=R footprint=R_0603 "
                                      "model3d=R_0603_3D")));

    rig.ctx.clearOverlay();
    const size_t before = rig.ctx.messages().size();
    REQUIRE(rig.run(QStringLiteral("FOOTLIB SOT23")).ok);
    QString info;
    const auto& msgs = rig.ctx.messages();
    for (size_t i = before; i < msgs.size(); ++i)
        info += msgs[i] + QLatin1Char('\n');
    CHECK(info.contains(QStringLiteral("footprint SOT23 —")));
    CHECK(info.contains(QLatin1String("pads=3")));
    CHECK(info.contains(QLatin1String("pad 1 at (-1.100,0.950)")));
    CHECK(info.contains(QLatin1String("size=0.600x0.700 shape=rect layer=TOP")));
}

TEST_CASE("footprint: FOOTLIB JSON exposes both footprints with their pads and the trio")
{
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("FOOTLIB JSON")).ok);
    const auto& msgs = rig.ctx.messages();
    REQUIRE(!msgs.empty());
    QJsonParseError err{};
    const QJsonDocument jd = QJsonDocument::fromJson(msgs.back().toUtf8(), &err);
    REQUIRE(err.error == QJsonParseError::NoError);
    const QJsonObject root = jd.object();

    const QJsonArray foots = root.value(QStringLiteral("footprints")).toArray();
    REQUIRE(foots.size() >= 2);
    bool sawR = false, sawSot = false;
    for (const QJsonValue& v : foots) {
        const QJsonObject o = v.toObject();
        const QString name = o.value(QStringLiteral("name")).toString();
        if (name == QLatin1String("R_0603")) {
            sawR = true;
            const QJsonArray pads = o.value(QStringLiteral("pads")).toArray();
            REQUIRE(pads.size() == 2);
            const QJsonObject p0 = pads.at(0).toObject();
            CHECK(p0.value(QStringLiteral("designator")).toString() == QLatin1String("1"));
            CHECK(p0.value(QStringLiteral("shape")).toString() == QLatin1String("rect"));
            CHECK(p0.value(QStringLiteral("layer")).toInt() == 1);
            CHECK(p0.value(QStringLiteral("centre")).toArray().at(0).toDouble()
                  == Approx(-0.825).margin(1e-6));
            CHECK(o.value(QStringLiteral("symbol")).toString() == QLatin1String("R"));
            CHECK(o.value(QStringLiteral("height_mm")).toDouble() == Approx(0.5).margin(1e-9));
        }
        if (name == QLatin1String("SOT23")) {
            sawSot = true;
            CHECK(o.value(QStringLiteral("pads")).toArray().size() == 3);
            CHECK(o.value(QStringLiteral("symbol")).toString() == QLatin1String("REG3"));
        }
    }
    CHECK(sawR);
    CHECK(sawSot);

    const QJsonArray trio = root.value(QStringLiteral("trio")).toArray();
    REQUIRE(trio.size() >= 2);
    // LIB-15 adds three real trios; the index is sorted by name, so R_0603 is
    // no longer necessarily the FIRST one. Find it by its component name — a
    // fixed index would be an assertion about ordering, not about the trio.
    bool sawRTrio = false;
    for (const QJsonValue& v : trio) {
        const QJsonObject t = v.toObject();
        if (t.value(QStringLiteral("component")).toString() == QLatin1String("R_0603")) {
            sawRTrio = true;
            CHECK(t.value(QStringLiteral("symbol")).toString() == QLatin1String("R"));
            CHECK(t.value(QStringLiteral("footprint")).toString() == QLatin1String("R_0603"));
            CHECK(t.value(QStringLiteral("model3d")).toString() == QLatin1String("R_0603_3D"));
        }
    }
    CHECK(sawRTrio);
}

TEST_CASE("footprint: a footprint read from its .vkd twice has the same digest")
{
    // The round-trip the card asks for, at the document level: save→load must
    // not change the block's entities (a footprint is read-only data, and the
    // library ships exactly what generated it).
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    const pcb::FootprintEntry* e = pcb::findFootprint(lib, QStringLiteral("R_0603"));
    REQUIRE(e != nullptr);

    QString error;
    std::unique_ptr<Document> first = NativeStore::load(e->file, error);
    REQUIRE(first != nullptr);
    const QString d1 = queryjson::documentDigest(*first);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString copy = QDir(dir.path()).filePath(QStringLiteral("R_0603.vkd"));
    REQUIRE(NativeStore::save(*first, copy, error));
    std::unique_ptr<Document> second = NativeStore::load(copy, error);
    REQUIRE(second != nullptr);
    CHECK(queryjson::documentDigest(*second) == d1);

    // And the metadata survives the round trip: it is what the index claims.
    const BlockDef* def = second->blockByName(QStringLiteral("R_0603"));
    REQUIRE(def != nullptr);
    pcb::FootprintEntry meta;
    QString metaError;
    REQUIRE(pcb::footprintMeta(def->meta, meta, &metaError));
    CHECK(meta.name == QLatin1String("R_0603"));
    CHECK(meta.heightMm == Approx(0.5).margin(1e-9));
    CHECK(meta.symbol == QLatin1String("R"));
    CHECK(meta.model3d == QLatin1String("R_0603_3D"));
    CHECK(meta.referenceLayer == 1);
    CHECK(meta.tags.contains(QStringLiteral("0603")));
}

TEST_CASE("footprint: a poured part survives save and reopen, and the digests match")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = QDir(dir.path()).filePath(QStringLiteral("board.vkd"));

    QString digest;
    {
        Rig rig;
        REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 100,50")).ok);
        REQUIRE(rig.run(QStringLiteral("FOOTPRINT SOT23 120,50 90")).ok);
        digest = queryjson::documentDigest(rig.doc);
        QString error;
        REQUIRE(NativeStore::save(rig.doc, path, error));
    }
    QString error;
    std::unique_ptr<Document> reopened = NativeStore::load(path, error);
    REQUIRE(reopened != nullptr);
    CHECK(queryjson::documentDigest(*reopened) == digest);

    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(*reopened);
    REQUIRE(comps.size() == 2);
    CHECK(comps.front().ref == QLatin1String("Q1"));
    CHECK(comps.front().pads == 3);
    CHECK(comps.back().ref == QLatin1String("R1"));
    CHECK(comps.back().pads == 2);
}

TEST_CASE("footprint: an unknown name is refused and pours nothing")
{
    Rig rig;
    const QString digest = queryjson::documentDigest(rig.doc);
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT NOSUCHPART 0,0")).ok);
    const QString text = rig.joinedMessages();
    CHECK(text.contains(QLatin1String("no footprint 'NOSUCHPART'")));
    CHECK(rig.doc.entityCount() == 0);
    CHECK(rig.doc.blocks().empty());
    CHECK(queryjson::documentDigest(rig.doc) == digest);
}

TEST_CASE("footprint: the pad entities are the ones the board already knows")
{
    // No second geometry model: a poured pad is `pcb.role="pad"` on the layer
    // the block states, and pcb::padFrame — the DRC's own reader — recovers its
    // frame. A silk line of the block is a `pcb.role="track"` on the overlay,
    // exactly as the .PcbDoc reader writes silkscreen.
    Rig rig;
    REQUIRE(rig.run(QStringLiteral("FOOTPRINT R_0603 0,0")).ok);

    int pads = 0, silk = 0, designators = 0;
    for (const EntityId id : rig.doc.drawOrder()) {
        const Entity* e = rig.doc.entity(id);
        REQUIRE(e != nullptr);
        const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
        CHECK(e->extra().value(QStringLiteral("pcb.comp")).toString() == QLatin1String("R1"));
        if (role == QLatin1String("pad")) {
            ++pads;
            pcb::PadFrame f;
            CHECK(pcb::padFrame(*e, f));
            CHECK(f.shape == pcb::PadShape::Rect);
            CHECK(pcb::padShapeToken(f.shape) == QLatin1String("rect"));
        } else if (role == QLatin1String("track")) {
            ++silk;
            CHECK(e->extra().value(QStringLiteral("pcb.layer")).toInt() == 33);
        } else if (role == QLatin1String("designator")) {
            ++designators;
            CHECK(e->extra().value(QStringLiteral("pcb.text")).toString()
                  == QLatin1String("R1"));
        }
    }
    CHECK(pads == 2);
    CHECK(silk == 5);          // five overlay lines in the library footprint
    CHECK(designators == 1);
    // The layers were created on demand, with the board palette's own names.
    CHECK(rig.doc.layerByName(QStringLiteral("PCB_Cu_Top")) != nullptr);
    CHECK(rig.doc.layerByName(QStringLiteral("PCB_Overlay_Top")) != nullptr);
}

TEST_CASE("footprint: the metadata contract is enforced, not guessed")
{
    // A block that states no `footprint` object is NOT a footprint entry: the
    // library warns instead of inventing a height of zero.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    {
        Document doc;
        BlockDef* def = doc.createBlock(QStringLiteral("NOMETA"), Vec2d{0, 0});
        def->entities.push_back(std::make_unique<PolylineEntity>(
            std::vector<PolyVertex>{PolyVertex{Vec2d{0, 0}, 0.0},
                                    PolyVertex{Vec2d{1, 0}, 0.0}},
            false));
        QString error;
        REQUIRE(NativeStore::save(doc, QDir(dir.path()).filePath(QStringLiteral("nom.vkd")),
                                  error));
    }
    const pcb::FootprintLibrary lib =
        pcb::scanFootprintLibrary({dir.path()});
    CHECK(lib.entries.empty());
    REQUIRE_FALSE(lib.warnings.isEmpty());
    CHECK(lib.warnings.join(QLatin1Char('\n')).contains(QLatin1String("no 'footprint' object")));

    // And the meta reader refuses a bag that omits the height.
    pcb::FootprintEntry out;
    QString error;
    CHECK_FALSE(pcb::footprintMeta(
        QJsonObject{{QStringLiteral("footprint"), QJsonObject{{QStringLiteral("name"), "X"}}}},
        out, &error));
    CHECK(error.contains(QLatin1String("height_mm")));
}
