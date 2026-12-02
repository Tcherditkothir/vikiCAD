#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStringList>
#include <QTemporaryDir>

#include "doc/Block.h"
#include "doc/Document.h"
#include "io/kicad/KicadModBlock.h"
#include "io/kicad/KicadModIo.h"
#include "io/kicad/KicadModWriter.h"
#include "pcb/FootprintLib.h"
#include "pcb/PadStack.h"

// LIB-4 — the KiCad gateway: read and write `.kicad_mod`.
//
// A `.kicad_mod` is a TEXT s-expression, and the second exchange path (the first
// being Altium's `.PcbLib`). What is locked here:
//
//  * both syntax generations are read — legacy `(module …)` and KiCad 6+
//    `(footprint … (version N))` — and an unknown version is REFUSED by name;
//  * the coordinate frame is flipped ONCE (KiCad stores Y down, the document
//    draws Y up) and the angles are NOT: measured against KiCad 9's own SVG
//    plot, `(at 0 0 30)` is drawn 30° counter-clockwise on screen;
//  * a legacy arc `(start CENTRE) (end POINT) (angle SWEEP)` becomes the same
//    three points as KiCad 6's `(start) (mid) (end)`, so the two generations
//    compare equal;
//  * the writer is the reader's inverse: read → write → read is the SAME digest
//    and the bytes are a fixed point;
//  * a native block (share/footprints/R_0603.vkd) survives the whole trip —
//    block → `.kicad_mod` → block — with the same pads and the same height;
//  * the refusals are named: unknown version, a self-referring polygon ring, a
//    value that is not a number in mm, a custom pad, a placed footprint;
//  * a real SnapEDA footprint (URL and sha256 in docs/DEVLOG.md) reads pad for
//    pad, and KiCad's own library reads too.

using namespace viki;
using Catch::Approx;

namespace {

// The modern form: what KiCad 6+ writes and what our writer emits.
const char* const kModern = R"((footprint "TEST-MOD"
  (version 20221018) (generator pcbnew)
  (layer "F.Cu")
  (descr "a stated footprint") (tags "test mod")
  (attr smd)
  (property "Height" "1.25")
  (fp_text reference "REF**" (at 0 -2.5) (layer "F.SilkS")
    (effects (font (size 1 1) (thickness 0.15))))
  (fp_text value "TEST-MOD" (at 0 2.5) (layer "F.Fab")
    (effects (font (size 1 1) (thickness 0.15))))
  (fp_line (start -1.5 -1) (end 1.5 -1)
    (stroke (width 0.12) (type solid)) (layer "F.SilkS"))
  (fp_rect (start -2 -1.5) (end 2 1.5)
    (stroke (width 0.05) (type solid)) (fill no) (layer "F.CrtYd"))
  (fp_poly (pts (xy 0 3) (xy -0.5 4) (xy 0.5 4))
    (stroke (width 0.1) (type solid)) (fill yes) (layer "F.SilkS"))
  (pad "1" smd rect (at -1 0) (size 0.9 0.6) (layers "F.Cu" "F.Paste" "F.Mask"))
  (pad "2" smd roundrect (at 1 0 15) (size 0.9 0.6) (layers "F.Cu" "F.Paste" "F.Mask")
    (roundrect_rratio 0.1))
  (pad "3" thru_hole circle (at 0 -3) (size 1.6 1.6) (drill 0.8) (layers "*.Cu" "*.Mask"))
  (model "${KIPRJMOD}/test.step"
    (offset (xyz 0.1 0.2 0.3))
    (scale (xyz 1 1 1))
    (rotate (xyz -90 0 0)))
))";

// The legacy form (KiCad 5): `(module …)`, unquoted layers, `(width …)`, and an
// arc stated as (start CENTRE) (end POINT) (angle SWEEP).
const char* const kLegacy = R"((module LEGACY-MOD (layer F.Cu) (tedit 60CF4B77)
  (fp_text reference REF** (at 0 -2) (layer F.SilkS)
    (effects (font (size 1 1) (thickness 0.15))))
  (fp_line (start -1 0) (end 1 0) (layer F.SilkS) (width 0.12))
  (fp_arc (start 0 0) (end 1 0) (angle 90) (layer F.SilkS) (width 0.2))
  (fp_poly (pts (xy 0 1) (xy 1 1) (xy 1 2)) (layer Dwgs.User) (width 0.01))
  (pad 1 smd rect (at -0.5 0) (size 0.6 0.5) (layers F.Cu F.Paste F.Mask))
))";

// A SnapEDA SOP-8 (see DEVLOG for the URL and the sha256 of the exact file).
const char* const kSnapedaDir = "/home/lex/computer/kicadmod-ref";
const char* const kSnapedaSop = "SOP65P490X110-8N.kicad_mod";

QString sha256Of(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromLatin1(
        QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}

const KicadModPad* padByNumber(const KicadModFootprint& fp, const QString& number)
{
    for (const KicadModPad& p : fp.pads)
        if (p.number == number)
            return &p;
    return nullptr;
}

} // namespace

TEST_CASE("kicad_mod: a modern footprint reads field by field, in the document's frame",
          "[kicadmod]")
{
    const KicadModFootprint fp = readKicadModText(QString::fromUtf8(kModern),
                                                  QStringLiteral("test.kicad_mod"));
    INFO(fp.error.toStdString());
    REQUIRE(fp.ok);
    CHECK(fp.name == QStringLiteral("TEST-MOD"));
    CHECK(fp.version == 20221018);
    CHECK(fp.generator == QStringLiteral("pcbnew"));
    CHECK(fp.layer == 1);
    CHECK(fp.layerName == QStringLiteral("F.Cu"));
    CHECK(fp.attr == QStringLiteral("smd"));
    CHECK(fp.descr == QStringLiteral("a stated footprint"));
    CHECK(fp.tags == QStringLiteral("test mod"));
    CHECK(fp.heightMm == Approx(1.25).margin(1e-9));

    REQUIRE(fp.padCount() == 3);

    // Pad 1: at (-1, 0) in the file; Y is flipped, so a file y of 0 stays 0 and
    // a file y of +3 becomes -3 in the document.
    const KicadModPad* p1 = padByNumber(fp, QStringLiteral("1"));
    REQUIRE(p1 != nullptr);
    CHECK(p1->kind == KicadPadKind::Smd);
    CHECK(p1->shape == KicadPadShape::Rect);
    CHECK(p1->position.x == Approx(-1.0).margin(1e-9));
    CHECK(p1->position.y == Approx(0.0).margin(1e-9));
    CHECK(p1->size.x == Approx(0.9).margin(1e-9));
    CHECK(p1->size.y == Approx(0.6).margin(1e-9));
    CHECK(p1->copperLayer == 1);

    // Pad 2 states a rotation. ANGLES ARE NOT FLIPPED: KiCad's own SVG plot of
    // `(at 0 0 30)` draws the long axis 30° counter-clockwise on screen, which is
    // what the document means too (measured, see the header of KicadModIo.h).
    const KicadModPad* p2 = padByNumber(fp, QStringLiteral("2"));
    REQUIRE(p2 != nullptr);
    CHECK(p2->shape == KicadPadShape::RoundRect);
    CHECK(p2->rotationDeg == Approx(15.0).margin(1e-9));
    CHECK(p2->roundrectRatio == Approx(0.1).margin(1e-9));

    // Pad 3 is through-hole on every copper layer, with its drill.
    const KicadModPad* p3 = padByNumber(fp, QStringLiteral("3"));
    REQUIRE(p3 != nullptr);
    CHECK(p3->kind == KicadPadKind::ThroughHole);
    CHECK(p3->copperLayer == 74);
    CHECK(p3->hasDrill());
    CHECK(p3->drillX == Approx(0.8).margin(1e-9));
    CHECK_FALSE(p3->ovalDrill());
    CHECK(p3->position.y == Approx(3.0).margin(1e-9)); // file said (-3)

    // Graphics: a line, a courtyard rectangle, a filled polygon.
    REQUIRE(fp.graphics.size() == 3);
    CHECK(fp.graphics[0].kind == KicadGraphicKind::Line);
    CHECK(fp.graphics[0].layer == 33); // F.SilkS
    CHECK(fp.graphics[0].width == Approx(0.12).margin(1e-9));
    CHECK(fp.graphics[0].pts[0].y == Approx(1.0).margin(1e-9)); // file said -1
    CHECK(fp.graphics[1].kind == KicadGraphicKind::Rect);
    CHECK(fp.graphics[1].layer == 71); // F.CrtYd -> Mechanical 15
    CHECK_FALSE(fp.graphics[1].filled);
    CHECK(fp.graphics[2].kind == KicadGraphicKind::Poly);
    CHECK(fp.graphics[2].filled);
    CHECK(fp.graphics[2].pts.size() == 3);

    // The courtyard is a FACT KiCad states (F.CrtYd), not a derivation.
    Vec2d lo, hi;
    REQUIRE(fp.courtyard(lo, hi));
    CHECK(lo.x == Approx(-2.0).margin(1e-9));
    CHECK(hi.x == Approx(2.0).margin(1e-9));
    CHECK(lo.y == Approx(-1.5).margin(1e-9));
    CHECK(hi.y == Approx(1.5).margin(1e-9));

    // LIB-10: and the layer is NAMED in the bag. KiCad is the one format that
    // states a courtyard — ON A LAYER — while an Altium library leaves the layer
    // to the vendor's convention, so the two paths must be tellable apart.
    {
        BlockDef block;
        const KicadModBlockResult made = buildKicadModBlock(fp, block);
        INFO(made.error.toStdString());
        REQUIRE(made.ok);
        pcb::FootprintEntry entry;
        QString metaError;
        REQUIRE(pcb::footprintMeta(block.meta, entry, &metaError));
        CHECK(entry.courtyardLayer == QStringLiteral("F.CrtYd"));
        CHECK(entry.courtyardRejectedLayer.isEmpty());
    }

    // Texts: the reference and the value, with their font.
    REQUIRE(fp.texts.size() == 2);
    CHECK(fp.texts[0].kind == QStringLiteral("reference"));
    CHECK(fp.texts[0].text == QStringLiteral("REF**"));
    CHECK(fp.texts[0].layer == 33);
    CHECK(fp.texts[0].height == Approx(1.0).margin(1e-9));
    CHECK(fp.texts[0].position.y == Approx(2.5).margin(1e-9)); // file said -2.5

    // The 3D model: a PATH plus a placement, never geometry.
    REQUIRE(fp.models.size() == 1);
    CHECK(fp.models[0].path == QStringLiteral("${KIPRJMOD}/test.step"));
    CHECK(fp.models[0].offsetX == Approx(0.1).margin(1e-9));
    CHECK(fp.models[0].rotateX == Approx(-90.0).margin(1e-9));
    CHECK(fp.models[0].scaleX == Approx(1.0).margin(1e-9));
}

TEST_CASE("kicad_mod: the legacy (module ...) form is read, arc and polygon included", "[kicadmod]")
{
    const KicadModFootprint fp = readKicadModText(QString::fromUtf8(kLegacy),
                                                  QStringLiteral("legacy.kicad_mod"));
    INFO(fp.error.toStdString());
    REQUIRE(fp.ok);
    CHECK(fp.name == QStringLiteral("LEGACY-MOD"));
    CHECK(fp.version == 0); // the generation is a FACT the read result states
    CHECK(fp.padCount() == 1);

    // The arc: (start CENTRE) (end POINT) (angle 90) becomes three points, the
    // same shape KiCad 6 states, so the two generations compare equal.
    const auto arc = std::find_if(fp.graphics.begin(), fp.graphics.end(),
                                  [](const KicadModGraphic& g) {
                                      return g.kind == KicadGraphicKind::Arc;
                                  });
    REQUIRE(arc != fp.graphics.end());
    CHECK(arc->legacyArc);
    REQUIRE(arc->pts.size() == 3);
    // start point (1,0) -> mid at 45° -> end at 90°, in the document's Y-up frame
    CHECK(arc->pts[0].x == Approx(1.0).margin(1e-9));
    CHECK(arc->pts[0].y == Approx(0.0).margin(1e-9));
    CHECK(arc->pts[1].x == Approx(std::cos(M_PI / 4)).margin(1e-9));
    CHECK(arc->pts[1].y == Approx(std::sin(M_PI / 4)).margin(1e-9));
    CHECK(arc->pts[2].x == Approx(0.0).margin(1e-6));
    CHECK(arc->pts[2].y == Approx(1.0).margin(1e-6));

    // A KiCad 5 polygon states no fill because a polygon WAS a filled zone.
    const auto poly = std::find_if(fp.graphics.begin(), fp.graphics.end(),
                                   [](const KicadModGraphic& g) {
                                       return g.kind == KicadGraphicKind::Poly;
                                   });
    REQUIRE(poly != fp.graphics.end());
    CHECK(poly->filled);
    CHECK(poly->layer == 70); // Dwgs.User -> Mechanical 14
}

TEST_CASE("kicad_mod: the writer is the reader's inverse, and the file is a fixed point",
          "[kicadmod]")
{
    const KicadModFootprint fp = readKicadModText(QString::fromUtf8(kModern));
    REQUIRE(fp.ok);

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("TEST-MOD.kicad_mod"));
    const KicadModWriteReport w = writeKicadModFile(path, fp);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.verified);
    CHECK(w.pads == 3);
    CHECK(w.sha256.size() == 64);
    CHECK(QFileInfo(path).size() == w.bytes);

    const KicadModFootprint back = readKicadMod(path);
    INFO(back.error.toStdString());
    REQUIRE(back.ok);
    CHECK(kicadModFootprintDigest(back) == kicadModFootprintDigest(fp));

    // The written text is what this writer would write AGAIN from the re-read
    // footprint: a function of the read result, not of the caller's spelling.
    CHECK(kicadModText(back) == kicadModText(fp));

    // And the legacy file, written by us, reads back as the SAME footprint: the
    // syntax generation is not the footprint's identity.
    const KicadModFootprint legacy = readKicadModText(QString::fromUtf8(kLegacy));
    REQUIRE(legacy.ok);
    const QString legacyPath = dir.filePath(QStringLiteral("LEGACY-MOD.kicad_mod"));
    const KicadModWriteReport lw = writeKicadModFile(legacyPath, legacy);
    INFO(lw.error.toStdString());
    REQUIRE(lw.ok);
    const KicadModFootprint legacyBack = readKicadMod(legacyPath);
    REQUIRE(legacyBack.ok);
    CHECK(legacyBack.version == 20241229); // re-written in the modern form
    CHECK(kicadModFootprintDigest(legacyBack) == kicadModFootprintDigest(legacy));
}

TEST_CASE("kicad_mod: a native footprint survives block -> .kicad_mod -> block", "[kicadmod]")
{
    const pcb::FootprintLibrary lib = pcb::scanFootprintLibrary();
    const pcb::FootprintEntry* entry = pcb::findFootprint(lib, QStringLiteral("R_0603"));
    INFO(lib.roots.join(QLatin1Char(' ')).toStdString());
    REQUIRE(entry != nullptr);
    const pcb::FootprintDefinition def = pcb::loadFootprint(*entry);
    REQUIRE(def.ok);
    const BlockDef* block = def.document->blockByName(QStringLiteral("R_0603"));
    REQUIRE(block != nullptr);

    const KicadModBlockExport exported = kicadModFootprintFromBlock(*block);
    INFO(exported.error.toStdString());
    REQUIRE(exported.ok);
    CHECK(exported.footprint.layerName == QStringLiteral("F.Cu"));
    CHECK(exported.footprint.attr == QStringLiteral("smd"));
    CHECK(exported.footprint.heightMm == Approx(0.5).margin(1e-9));

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("R_0603.kicad_mod"));
    const KicadModWriteReport w = writeKicadModFile(path, exported.footprint);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.verified);

    const KicadModFootprint back = readKicadMod(path);
    REQUIRE(back.ok);
    CHECK(kicadModFootprintDigest(back) == kicadModFootprintDigest(exported.footprint));

    BlockDef rebuilt;
    const KicadModBlockResult bridged = buildKicadModBlock(back, rebuilt);
    INFO(bridged.error.toStdString());
    REQUIRE(bridged.ok);

    // THE PADS, before and after, in the document's own vocabulary.
    const std::vector<pcb::FootprintPad> before = pcb::readBlockPads(*block);
    const std::vector<pcb::FootprintPad> after = pcb::readBlockPads(rebuilt);
    REQUIRE(before.size() == 2);
    REQUIRE(after.size() == before.size());
    for (size_t i = 0; i < before.size(); ++i) {
        CHECK(after[i].designator == before[i].designator);
        CHECK(after[i].centre.x == Approx(before[i].centre.x).margin(1e-6));
        CHECK(after[i].centre.y == Approx(before[i].centre.y).margin(1e-6));
        CHECK(after[i].size.w == Approx(before[i].size.w).margin(1e-6));
        CHECK(after[i].size.h == Approx(before[i].size.h).margin(1e-6));
        CHECK(int(after[i].shape) == int(before[i].shape));
        CHECK(after[i].layer == before[i].layer);
    }

    // The HEIGHT travels too: the format states none, so it rides in a property
    // KiCad preserves verbatim, and the block reads it back.
    pcb::FootprintEntry meta;
    QString metaError;
    REQUIRE(pcb::footprintMeta(rebuilt.meta, meta, &metaError));
    CHECK(meta.heightMm == Approx(0.5).margin(1e-9));
    CHECK(meta.referenceLayer == 1);
    // The COURTYARD does not travel, and the bridge says so: the block states
    // 3.1 x 1.6 mm as metadata and draws nothing on the courtyard layer, while a
    // KiCad courtyard IS geometry on F.CrtYd. Writing one would place it by
    // guess (the metadata states no centre).
    CHECK(def.entry.courtyardW > 0.0);
    CHECK(meta.courtyardW == Approx(0.0).margin(1e-9));
    CHECK(exported.notes.join(QLatin1Char('\n')).contains(QLatin1String("courtyard")));
}

TEST_CASE("kicad_mod: what cannot be read faithfully is refused BY NAME", "[kicadmod]")
{
    SECTION("an unknown syntax version") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral(
            "(footprint \"X\" (version 20991231) (generator x) (layer \"F.Cu\")\n"
            "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("20991231")));
        CHECK(fp.error.contains(QLatin1String("not one this reader knows")));
    }
    SECTION("a (footprint ...) with no version at all") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral(
            "(footprint \"X\" (generator x) (layer \"F.Cu\")\n"
            "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("states no (version")));
    }
    SECTION("a polygon ring that returns to its first vertex before closing") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral(
            "(footprint \"X\" (version 20241229) (generator x) (layer \"F.Cu\")\n"
            "  (fp_poly (pts (xy 0 0) (xy 1 0) (xy 0 0) (xy 1 1))\n"
            "    (stroke (width 0.1) (type solid)) (fill yes) (layer \"F.SilkS\"))\n"
            "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("returns to its first vertex")));
    }
    SECTION("a polygon point that is not an (xy x y)") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral(
            "(footprint \"X\" (version 20241229) (generator x) (layer \"F.Cu\")\n"
            "  (fp_poly (pts (xy 0 0) (arc (start 0 0) (mid 1 1) (end 2 0)) (xy 1 1))\n"
            "    (stroke (width 0.1) (type solid)) (fill yes) (layer \"F.SilkS\"))\n"
            "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("not an (xy x y)")));
    }
    SECTION("a value that is not a number in millimetres (no unit can be assumed)") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral(
            "(footprint \"X\" (version 20241229) (generator x) (layer \"F.Cu\")\n"
            "  (pad \"1\" smd rect (at 0 0) (size 1.5mm 1) (layers \"F.Cu\")))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("no unit can be assumed")));
    }
    SECTION("a custom pad") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral(
            "(footprint \"X\" (version 20241229) (generator x) (layer \"F.Cu\")\n"
            "  (pad \"1\" smd custom (at 0 0) (size 1 1) (layers \"F.Cu\")\n"
            "    (primitives (gr_poly (pts (xy 0 0) (xy 1 0) (xy 1 1))))))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("custom shape")));
    }
    SECTION("a footprint placed away from its origin") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral(
            "(footprint \"X\" (version 20241229) (generator x) (layer \"F.Cu\")\n"
            "  (at 10 20)\n"
            "  (pad \"1\" smd rect (at 0 0) (size 1 1) (layers \"F.Cu\")))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("states a placement")));
    }
    SECTION("a file that is not a footprint at all") {
        const KicadModFootprint fp = readKicadModText(QStringLiteral("(kicad_pcb (version 1))"));
        CHECK_FALSE(fp.ok);
        CHECK(fp.error.contains(QLatin1String("not a KiCad footprint")));
    }
    SECTION("writing refuses an octagon pad and a thru-hole pad with no drill") {
        const KicadModFootprint ok0 = readKicadModText(QString::fromUtf8(kModern));
        REQUIRE(ok0.ok);
        QTemporaryDir dir;
        REQUIRE(dir.isValid());

        KicadModFootprint octo = ok0;
        octo.pads[0].shape = KicadPadShape::Rect;   // keep the first pad writable
        octo.pads[1].shape = KicadPadShape::RoundRect;
        octo.pads[1].roundrectRatio = 0.75;         // out of (0, 0.5]
        KicadModWriteReport r = writeKicadModFile(dir.filePath(QStringLiteral("a.kicad_mod")), octo);
        CHECK_FALSE(r.ok);
        CHECK(r.error.contains(QLatin1String("round-rect ratio")));
        CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("a.kicad_mod"))));

        KicadModFootprint tht = ok0;
        tht.pads[2].drillX = 0.0;
        tht.pads[2].drillY = 0.0;
        tht.pads[2].kind = KicadPadKind::ThroughHole;
        r = writeKicadModFile(dir.filePath(QStringLiteral("b.kicad_mod")), tht);
        CHECK_FALSE(r.ok);
        CHECK(r.error.contains(QLatin1String("through-hole pad with no drill")));
        CHECK_FALSE(QFile::exists(dir.filePath(QStringLiteral("b.kicad_mod"))));
    }
}

TEST_CASE("kicad_mod: the block bridge names what the document cannot hold", "[kicadmod]")
{
    const KicadModFootprint fp = readKicadModText(QString::fromUtf8(kModern));
    REQUIRE(fp.ok);
    BlockDef block;
    const KicadModBlockResult r = buildKicadModBlock(fp, block);
    INFO(r.error.toStdString());
    REQUIRE(r.ok);
    CHECK(r.pads == 3);
    CHECK(r.strokes == 3);
    CHECK(r.texts == 2);
    // The round-rect pad lost its corner radius, and the bridge SAYS so.
    CHECK(r.squarishPads == 1);
    CHECK(!r.notes.isEmpty());
    CHECK(r.notes.join(QLatin1Char('\n')).contains(QLatin1String("round-rect")));
    CHECK(r.notes.join(QLatin1Char('\n')).contains(QLatin1String("through-hole pad")));
    CHECK(r.notes.join(QLatin1Char('\n')).contains(QLatin1String("3D model")));

    // The pads are the document's own entities: padFrame reads them back.
    const std::vector<pcb::FootprintPad> pads = pcb::readBlockPads(block);
    REQUIRE(pads.size() == 3);
    const pcb::FootprintPad* p3 = nullptr;
    for (const pcb::FootprintPad& p : pads)
        if (p.designator == QLatin1String("3"))
            p3 = &p;
    REQUIRE(p3 != nullptr);
    CHECK(p3->layer == 74); // every copper layer, as the file states
    // LIB-6: the DRILL is carried (pcb.hole, mm) — the tag a footprint control
    // reads to refuse a pad narrower than its own hole.
    CHECK(p3->holeMm == Approx(0.8).margin(1e-9));
    for (const pcb::FootprintPad& p : pads)
        if (p.designator != QLatin1String("3"))
            CHECK(p.holeMm == 0.0);

    // A trapezoid pad has no native shape: refused, never squared.
    KicadModFootprint trap = fp;
    trap.pads[0].shape = KicadPadShape::Trapezoid;
    BlockDef other;
    const KicadModBlockResult tr = buildKicadModBlock(trap, other);
    CHECK_FALSE(tr.ok);
    CHECK(tr.error.contains(QLatin1String("trapezoid")));
}

// LIB-9 — THE KiCad VOCABULARY OF A BARE HOLE. `np_thru_hole` is the pad that
// carries no copper ring: the same fact Altium states with `plated = 0`, and the
// one the measured B2B-XH-AM archive (pad MH1) and 524265-E (pads 11/12) state.
TEST_CASE("kicad_mod: np_thru_hole becomes pcb.plated \"0\" in the native block", "[kicadmod]")
{
    const char* const bare = R"((footprint "BARE-MOD"
  (version 20221018) (generator pcbnew)
  (layer "F.Cu")
  (attr through_hole)
  (pad "1" thru_hole rect (at 0 0) (size 1.6 1.6) (drill 0.8) (layers "*.Cu" "*.Mask"))
  (pad "MH1" np_thru_hole circle (at 2.54 0) (size 1.3 1.3) (drill 1.3)
    (layers "*.Cu" "*.Mask"))
))";
    const KicadModFootprint fp = readKicadModText(QString::fromUtf8(bare),
                                                  QStringLiteral("bare.kicad_mod"));
    INFO(fp.error.toStdString());
    REQUIRE(fp.ok);
    REQUIRE(fp.padCount() == 2);
    const KicadModPad* mh1 = padByNumber(fp, QStringLiteral("MH1"));
    REQUIRE(mh1 != nullptr);
    CHECK(mh1->kind == KicadPadKind::NpThroughHole);

    BlockDef block;
    const KicadModBlockResult r = buildKicadModBlock(fp, block);
    INFO(r.error.toStdString());
    REQUIRE(r.ok);

    // The tag both bridges write, from each one's own vocabulary.
    QString mh1Tag;
    QString p1Tag;
    for (const auto& e : block.entities) {
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        const QString d = e->extra().value(QStringLiteral("pcb.pad")).toString();
        const QString tag = e->extra().value(QLatin1String(pcb::kPadPlatedKey)).toString();
        if (d == QLatin1String("MH1"))
            mh1Tag = tag;
        else if (d == QLatin1String("1"))
            p1Tag = tag;
    }
    CHECK(mh1Tag == QStringLiteral("0"));
    CHECK(p1Tag == QStringLiteral("1"));

    // And the model a control reads: the bare hole is not plated, the other is.
    const std::vector<pcb::FootprintPad> pads = pcb::readBlockPads(block);
    REQUIRE(pads.size() == 2);
    for (const pcb::FootprintPad& p : pads) {
        if (p.designator == QLatin1String("MH1")) {
            CHECK_FALSE(p.plated);
            CHECK(p.holeMm == Approx(1.3).margin(1e-9));
        } else if (p.designator == QLatin1String("1")) {
            CHECK(p.plated);
            CHECK(p.holeMm == Approx(0.8).margin(1e-9));
        }
    }
}

TEST_CASE("kicad_mod: a real SnapEDA footprint reads pad for pad", "[kicadmod][ref]")
{
    const QString path = QDir(QString::fromLatin1(kSnapedaDir))
                             .filePath(QString::fromLatin1(kSnapedaSop));
    if (!QFile::exists(path))
        SKIP("the SnapEDA reference footprint is not on this machine (~/computer/kicadmod-ref)");
    // The exact file the DEVLOG names, by content.
    CHECK(sha256Of(path)
          == QStringLiteral("8a638d02d39729ce21fd5c4ffac616381193269d6f58209b7c5de012d9746832"));

    const KicadModFootprint fp = readKicadMod(path);
    INFO(fp.error.toStdString());
    REQUIRE(fp.ok);
    CHECK(fp.name == QStringLiteral("SOP65P490X110-8N"));
    CHECK(fp.version == 20221018);
    CHECK(fp.padCount() == 8);

    const double tol = 1e-6;
    struct Expect {
        const char* number;
        double x, y, sx, sy;
    };
    // The file's own numbers, Y flipped: pads 1..4 on the left column (x =
    // -2.15) from y = -0.975 to +0.975, pads 5..8 on the right column.
    const Expect expected[8] = {
        {"1", -2.15, 0.975, 1.47, 0.48},  {"2", -2.15, 0.325, 1.47, 0.48},
        {"3", -2.15, -0.325, 1.47, 0.48}, {"4", -2.15, -0.975, 1.47, 0.48},
        {"5", 2.15, -0.975, 1.47, 0.48},  {"6", 2.15, -0.325, 1.47, 0.48},
        {"7", 2.15, 0.325, 1.47, 0.48},   {"8", 2.15, 0.975, 1.47, 0.48},
    };
    for (const Expect& e : expected) {
        const KicadModPad* p = padByNumber(fp, QString::fromLatin1(e.number));
        REQUIRE(p != nullptr);
        CHECK(p->position.x == Approx(e.x).margin(tol));
        CHECK(p->position.y == Approx(e.y).margin(tol));
        CHECK(p->size.x == Approx(e.sx).margin(tol));
        CHECK(p->size.y == Approx(e.sy).margin(tol));
        CHECK(p->shape == KicadPadShape::RoundRect);
        CHECK(p->roundrectRatio == Approx(0.06).margin(tol));
        CHECK(p->copperLayer == 1);
    }

    // Its 3D model is a REFERENCE with a placement, and the reference is
    // relative to the project — carried verbatim.
    REQUIRE(fp.models.size() == 1);
    CHECK(fp.models[0].path.contains(QLatin1String("TPS3619-50DGK.step")));
    CHECK(fp.models[0].rotateX == Approx(-90.0).margin(1e-9));

    // Read → write → read: same digest on a REAL vendor file.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("SOP65P490X110-8N.kicad_mod"));
    const KicadModWriteReport w = writeKicadModFile(out, fp);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.verified);
    const KicadModFootprint back = readKicadMod(out);
    REQUIRE(back.ok);
    CHECK(kicadModFootprintDigest(back) == kicadModFootprintDigest(fp));
}

TEST_CASE("kicad_mod: KiCad's own library reads too, courtyard included",
          "[kicadmod][ref]")
{
    const QString path = QStringLiteral(
        "/usr/share/kicad/footprints/Package_TO_SOT_SMD.pretty/SOT-23-5.kicad_mod");
    if (!QFile::exists(path))
        SKIP("KiCad's footprint library is not installed on this machine");

    const KicadModFootprint fp = readKicadMod(path);
    INFO(fp.error.toStdString());
    REQUIRE(fp.ok);
    CHECK(fp.name == QStringLiteral("SOT-23-5"));
    CHECK(fp.padCount() == 5);
    CHECK(fp.version == 20241229);
    // The courtyard is the one KiCad draws on F.CrtYd — a stated fact, not a
    // derivation.
    Vec2d lo, hi;
    REQUIRE(fp.courtyard(lo, hi));
    // The file's own F.CrtYd rectangle: x [-2.05, 2.05], y [-1.7, 1.7].
    CHECK(hi.x - lo.x == Approx(4.1).margin(1e-6));
    CHECK(hi.y - lo.y == Approx(3.4).margin(1e-6));

    // The reference is the property form KiCad 9 writes, not fp_text: both are
    // read as a text of kind "reference".
    bool sawReference = false;
    for (const KicadModText& t : fp.texts)
        if (t.kind == QLatin1String("reference"))
            sawReference = true;
    CHECK(sawReference);
}
