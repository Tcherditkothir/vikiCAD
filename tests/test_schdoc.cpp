#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QMap>
#include <QTemporaryDir>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/SchDocIo.h"

using namespace viki;
using Catch::Approx;

namespace {

// ---------------------------------------------------------------- fixtures
//
// A .SchDoc is an OLE2 compound document whose "FileHeader" stream holds the
// property records. Rather than committing a binary blob, the golden files are
// BUILT here: a minimal but valid compound document (header, FAT, directory,
// mini-FAT, mini stream) around a hand-written record list. That keeps the
// test readable and lets it cover both record framings the reader accepts.

void put16(QByteArray& b, int off, quint16 v)
{
    b[off] = char(v & 0xFF);
    b[off + 1] = char((v >> 8) & 0xFF);
}

void put32(QByteArray& b, int off, quint32 v)
{
    for (int i = 0; i < 4; ++i)
        b[off + i] = char((v >> (8 * i)) & 0xFF);
}

void put64(QByteArray& b, int off, quint64 v)
{
    for (int i = 0; i < 8; ++i)
        b[off + i] = char((v >> (8 * i)) & 0xFF);
}

// Directory entry: 128 bytes, name in UTF-16LE with its terminator.
void putDirEntry(QByteArray& b, int off, const QString& name, int type, quint32 start,
                 quint64 size)
{
    for (int i = 0; i < 128; ++i)
        b[off + i] = 0;
    const int chars = name.size() + 1;
    put16(b, off + 64, quint16(chars * 2));
    for (int i = 0; i < name.size(); ++i)
        put16(b, off + 2 * i, name.at(i).unicode());
    b[off + 66] = char(type);
    b[off + 67] = 1; // black node
    put32(b, off + 68, 0xFFFFFFFF); // left
    put32(b, off + 72, 0xFFFFFFFF); // right
    put32(b, off + 76, 0xFFFFFFFF); // child
    put32(b, off + 116, start);
    put64(b, off + 120, size);
}

// `framing` 4 = AD (u32 length, payload); 2 = Protel (u16 length, 0x00, type).
QByteArray buildStream(const QStringList& records, int framing)
{
    QByteArray out;
    for (const QString& r : records) {
        const QByteArray payload = r.toLatin1();
        if (framing == 4) {
            QByteArray len(4, '\0');
            put32(len, 0, quint32(payload.size()));
            out += len;
        } else {
            QByteArray len(4, '\0');
            put16(len, 0, quint16(payload.size()));
            len[3] = 0; // type byte (the RECORD= property carries the truth)
            out += len;
        }
        out += payload;
    }
    return out;
}

QByteArray wrapInCfb(const QByteArray& stream)
{
    // Sectors: 0 = FAT, 1 = directory, 2 = mini-FAT, 3.. = mini stream.
    const int miniSectors = (stream.size() + 63) / 64;
    const int miniStreamSectors = std::max(1, (miniSectors * 64 + 511) / 512);

    QByteArray doc(512 * (4 + miniStreamSectors), '\0');
    const char magic[8] = {char(0xD0), char(0xCF), 0x11, char(0xE0),
                           char(0xA1), char(0xB1), 0x1A, char(0xE1)};
    for (int i = 0; i < 8; ++i)
        doc[i] = magic[i];
    put16(doc, 0x18, 0x003E);      // minor version
    put16(doc, 0x1A, 3);           // major version 3 = 512-byte sectors
    put16(doc, 0x1C, 0xFFFE);      // little endian
    put16(doc, 0x1E, 9);           // sector size 2^9
    put16(doc, 0x20, 6);           // mini sector size 2^6
    put32(doc, 0x2C, 1);           // FAT sectors
    put32(doc, 0x30, 1);           // first directory sector
    put32(doc, 0x38, 4096);        // mini stream cutoff
    put32(doc, 0x3C, 2);           // first mini-FAT sector
    put32(doc, 0x40, 1);           // mini-FAT sectors
    put32(doc, 0x44, 0xFFFFFFFE);  // no DIFAT chain
    put32(doc, 0x48, 0);
    put32(doc, 0x4C, 0);           // FAT lives in sector 0
    for (int i = 1; i < 109; ++i)
        put32(doc, 0x4C + 4 * i, 0xFFFFFFFF);

    // FAT (sector 0 at offset 512).
    const int fat = 512;
    for (int i = 0; i < 128; ++i)
        put32(doc, fat + 4 * i, 0xFFFFFFFF);
    put32(doc, fat + 0, 0xFFFFFFFD); // sector 0 is the FAT itself
    put32(doc, fat + 4, 0xFFFFFFFE); // directory is one sector
    put32(doc, fat + 8, 0xFFFFFFFE); // mini-FAT is one sector
    for (int i = 0; i < miniStreamSectors; ++i)
        put32(doc, fat + 12 + 4 * i,
              i + 1 < miniStreamSectors ? quint32(4 + i) : 0xFFFFFFFE);

    // Directory (sector 1 at offset 1024): root, FileHeader, two free slots.
    const int dir = 1024;
    putDirEntry(doc, dir, QStringLiteral("Root Entry"), 5, 3, quint64(miniSectors * 64));
    putDirEntry(doc, dir + 128, QStringLiteral("FileHeader"), 2, 0, quint64(stream.size()));
    putDirEntry(doc, dir + 256, QString(), 0, 0xFFFFFFFF, 0);
    putDirEntry(doc, dir + 384, QString(), 0, 0xFFFFFFFF, 0);

    // Mini-FAT (sector 2 at offset 1536).
    const int miniFat = 1536;
    for (int i = 0; i < 128; ++i)
        put32(doc, miniFat + 4 * i, 0xFFFFFFFF);
    for (int i = 0; i < miniSectors - 1; ++i)
        put32(doc, miniFat + 4 * i, quint32(i + 1));
    if (miniSectors > 0)
        put32(doc, miniFat + 4 * (miniSectors - 1), 0xFFFFFFFE);

    // Mini stream (sector 3 onward at offset 2048).
    for (int i = 0; i < stream.size(); ++i)
        doc[1536 + 512 + i] = stream.at(i);
    return doc;
}

QString writeTemp(const QTemporaryDir& dir, const char* name, const QByteArray& data)
{
    const QString path = dir.path() + QLatin1Char('/') + QLatin1String(name);
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly));
    f.write(data);
    f.close();
    return path;
}

// One tiny but complete sheet: page frame, one filled box, one pin pointing up
// from the box top (LOCATION is on the body, the electrical end is 20 units
// above), a wire that starts exactly there, a junction on it, a net label, and
// a designator.
QStringList goldenRecords()
{
    return {
        QStringLiteral("|HEADER=Protel for Windows - Schematic Capture Binary File "
                       "Version 5.0|"),
        QStringLiteral("|RECORD=31|FONTIDCOUNT=1|SIZE1=10|FONTNAME1=Times New Roman|"
                       "SYSTEMFONT=1|CUSTOMX=1000|CUSTOMY=800|BORDERON=T|"),
        QStringLiteral("|RECORD=14|OWNERINDEX=1|LOCATION.X=100|LOCATION.Y=100|"
                       "CORNER.X=200|CORNER.Y=160|COLOR=128|AREACOLOR=11599871|"
                       "ISSOLID=T|LINEWIDTH=1|"),
        QStringLiteral("|RECORD=2|OWNERINDEX=1|PINCONGLOMERATE=41|PINLENGTH=20|"
                       "LOCATION.X=110|LOCATION.Y=160|NAME=IN|DESIGNATOR=1|"),
        QStringLiteral("|RECORD=27|LOCATIONCOUNT=2|X1=110|Y1=180|X2=200|Y2=180|"
                       "LINEWIDTH=1|COLOR=8388608|"),
        QStringLiteral("|RECORD=29|LOCATION.X=150|LOCATION.Y=180|COLOR=128|"),
        QStringLiteral("|RECORD=25|LOCATION.X=150|LOCATION.Y=181|TEXT=SIG|FONTID=1|"
                       "COLOR=128|"),
        QStringLiteral("|RECORD=34|OWNERINDEX=1|LOCATION.X=120|LOCATION.Y=165|"
                       "TEXT=U1|FONTID=1|COLOR=128|"),
    };
}

// A sheet that states its footprints the modern Altium way: no
// `NAME=Footprint` parameter anywhere, one implementation list (RECORD=44) per
// component, and one RECORD=45 per model. S5M0PCBA1 has exactly this shape —
// 44 component records, 185 model records, 0 footprint parameters — so a reader
// that only looks at the parameter calls every part unplaced.
QStringList modelLinkRecords()
{
    return {
        QStringLiteral("|HEADER=Protel for Windows - Schematic Capture Binary File "
                       "Version 5.0|"),
        QStringLiteral("|RECORD=31|FONTIDCOUNT=1|SIZE1=10|FONTNAME1=Times New Roman|"
                       "CUSTOMX=1000|CUSTOMY=800|BORDERON=T|"),
        // VREG-5V: an SI model, a STALE PCBLIB model, then the CURRENT one.
        QStringLiteral("|RECORD=1|LIBREFERENCE=VREG|LOCATION.X=300|LOCATION.Y=200|"
                       "CURRENTPARTID=1|"),
        QStringLiteral("|RECORD=34|OWNERINDEX=2|LOCATION.X=300|LOCATION.Y=230|"
                       "TEXT=VREG-5V|FONTID=1|COLOR=8388608|"),
        QStringLiteral("|RECORD=41|OWNERINDEX=2|NAME=Value|TEXT=*|FONTID=1|ISHIDDEN=T|"),
        QStringLiteral("|RECORD=44|OWNERINDEX=2|"),
        QStringLiteral("|RECORD=45|OWNERINDEX=5|MODELTYPE=SI|MODELNAME=VREG_TS2937|"
                       "ISCURRENT=T|"),
        QStringLiteral("|RECORD=45|OWNERINDEX=5|MODELTYPE=PCBLIB|MODELNAME=RESC2012X65N|"),
        QStringLiteral("|RECORD=45|OWNERINDEX=5|MODELTYPE=PCBLIB|"
                       "MODELNAME=SOT230P700X180-4N|ISCURRENT=T|"),
        // TOF_AVG: one PCBLIB model and no ISCURRENT at all — the only one there
        // is is still the pattern.
        QStringLiteral("|RECORD=1|LIBREFERENCE=Header 6|LOCATION.X=500|LOCATION.Y=200|"),
        QStringLiteral("|RECORD=34|OWNERINDEX=9|LOCATION.X=500|LOCATION.Y=230|"
                       "TEXT=TOF_AVG|FONTID=1|COLOR=8388608|"),
        QStringLiteral("|RECORD=44|OWNERINDEX=9|"),
        QStringLiteral("|RECORD=45|OWNERINDEX=11|MODELTYPE=PCBLIB|MODELNAME=HDR1X6|"),
        // D7: no implementation list at all — its footprint stays unstated.
        QStringLiteral("|RECORD=1|LIBREFERENCE=LED|LOCATION.X=700|LOCATION.Y=200|"),
        QStringLiteral("|RECORD=34|OWNERINDEX=13|LOCATION.X=700|LOCATION.Y=230|"
                       "TEXT=D7|FONTID=1|COLOR=8388608|"),
    };
}

const Layer* layerOf(const Document& doc, const Entity* e)
{
    return doc.layer(e->layerId());
}

template <typename T>
std::vector<const T*> entitiesOfType(const Document& doc)
{
    std::vector<const T*> out;
    for (const EntityId id : doc.drawOrder())
        if (const auto* e = dynamic_cast<const T*>(doc.entity(id)))
            out.push_back(e);
    return out;
}

// Real Altium sheets on this machine (SKIP when absent).
const char* kSchRef = "/home/lex/computer/sch-ref";

bool haveRef()
{
    return QFileInfo::exists(QString::fromLatin1(kSchRef) + QStringLiteral("/S5M0PCBA1.SchDoc"));
}

QString ref(const char* name)
{
    return QString::fromLatin1(kSchRef) + QLatin1Char('/') + QLatin1String(name);
}

} // namespace

TEST_CASE("SchDoc: a hand-built compound document reads back record for record", "[schdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QByteArray cfb = wrapInCfb(buildStream(goldenRecords(), 4));
    const QString path = writeTemp(dir, "goldenA.SchDoc", cfb);

    REQUIRE(looksLikeSchDoc(path));
    const SchDocImportResult r = importSchDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.error.isEmpty());
    REQUIRE(r.records == 8);
    REQUIRE(r.components == 0); // no RECORD=1 in this fixture
    REQUIRE(r.pins == 1);
    REQUIRE(r.skipped == 0);
    REQUIRE(r.document != nullptr);

    const Document& doc = *r.document;
    // Page frame + filled box (outline + fill) + pin (line + name) + wire +
    // junction + net label + designator.
    REQUIRE(doc.entityCount() == 9);

    // The page frame is the sheet's CUSTOMX/Y at 0.254 mm per unit.
    REQUIRE(r.sheetSize.contains(QStringLiteral("254.0")));
    REQUIRE(r.sheetSize.contains(QStringLiteral("203.2")));

    // Five named layers, and the default layer "0" is gone.
    QStringList names;
    for (const Layer& l : doc.layers())
        names << l.name;
    REQUIRE(names.contains(QStringLiteral("Composants")));
    REQUIRE(names.contains(QStringLiteral("Fils")));
    REQUIRE_FALSE(names.contains(QStringLiteral("0")));

    // The wire lives on "Fils" with its real 10-mil width, in millimetres.
    const auto polys = entitiesOfType<PolylineEntity>(doc);
    REQUIRE(polys.size() >= 3); // page frame, box outline, wire
    bool sawWire = false;
    for (const PolylineEntity* p : polys) {
        if (layerOf(doc, p)->name != QLatin1String("Fils"))
            continue;
        sawWire = true;
        REQUIRE(p->vertices().size() == 2);
        REQUIRE(p->width() == Approx(0.254).margin(1e-9));
        REQUIRE(p->vertices()[0].pos.x == Approx(110 * 0.254).margin(1e-9));
        REQUIRE(p->vertices()[0].pos.y == Approx(180 * 0.254).margin(1e-9));
    }
    REQUIRE(sawWire);

    // The filled box keeps its fill (a SOLID hatch carrying AREACOLOR).
    const auto hatches = entitiesOfType<HatchEntity>(doc);
    REQUIRE(hatches.size() == 1);
    REQUIRE(hatches[0]->pattern == QLatin1String("SOLID"));

    // Junction = a small circle on the wire layer, at the wire's coordinates.
    const auto circles = entitiesOfType<CircleEntity>(doc);
    REQUIRE(circles.size() == 1);
    REQUIRE(circles[0]->center().x == Approx(150 * 0.254).margin(1e-9));
    REQUIRE(circles[0]->center().y == Approx(180 * 0.254).margin(1e-9));

    // Text: the pin name, the net label and the designator, all at the
    // 10-unit font line spacing (10 * 0.254 * 0.875 mm em size).
    const auto texts = entitiesOfType<TextEntity>(doc);
    REQUIRE(texts.size() == 3);
    QStringList strings;
    for (const TextEntity* t : texts) {
        strings << t->text();
        REQUIRE(t->height() == Approx(10 * 0.254 * 0.875).margin(1e-6));
    }
    strings.sort();
    REQUIRE(strings == QStringList{QStringLiteral("IN"), QStringLiteral("SIG"),
                                   QStringLiteral("U1")});
}

TEST_CASE("SchDoc: the Protel record framing is accepted too", "[schdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path =
        writeTemp(dir, "goldenB.SchDoc", wrapInCfb(buildStream(goldenRecords(), 2)));
    REQUIRE(looksLikeSchDoc(path));
    const SchDocImportResult r = importSchDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.records == 8);
    REQUIRE(r.document->entityCount() == 9);
}

TEST_CASE("SchDoc: a footprint stated through the implementation list is read", "[schdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path =
        writeTemp(dir, "modellinks.SchDoc", wrapInCfb(buildStream(modelLinkRecords(), 4)));
    REQUIRE(looksLikeSchDoc(path));
    const SchDocImportResult r = importSchDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.components == 3);

    QMap<QString, QString> fp; // designator → the footprint the sheet states
    for (const EntityId id : r.document->drawOrder()) {
        const Entity* e = r.document->entity(id);
        if (!e)
            continue;
        const QJsonObject x = e->extra();
        const QString d = x.value(QStringLiteral("sch.comp")).toString();
        if (d.isEmpty())
            continue;
        fp[d] = x.value(QStringLiteral("sch.compfp")).toString();
    }
    REQUIRE(fp.size() == 3);
    // The CURRENT PCBLIB model — neither the stale PCBLIB one nor the SI model.
    REQUIRE(fp.value(QStringLiteral("VREG-5V")) == QStringLiteral("SOT230P700X180-4N"));
    // No ISCURRENT anywhere: the only PCBLIB model there is is the pattern.
    REQUIRE(fp.value(QStringLiteral("TOF_AVG")) == QStringLiteral("HDR1X6"));
    // No implementation list at all: unstated, and never invented.
    REQUIRE(fp.value(QStringLiteral("D7")).isEmpty());
}

TEST_CASE("SchDoc: a pin's electrical end is LOCATION + direction * PINLENGTH", "[schdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path =
        writeTemp(dir, "goldenC.SchDoc", wrapInCfb(buildStream(goldenRecords(), 4)));
    const SchDocImportResult r = importSchDoc(path);
    REQUIRE(r.ok);

    // PINCONGLOMERATE=41 -> orientation 1 (up), PINLENGTH 20 units. The wire
    // starts at (110, 180) and so must the pin tip: (110, 160+20).
    const auto polys = entitiesOfType<PolylineEntity>(*r.document);
    bool pinEndsAtWire = false;
    for (const PolylineEntity* p : polys) {
        if (layerOf(*r.document, p)->name != QLatin1String("Composants"))
            continue;
        if (p->vertices().size() != 2)
            continue;
        const Vec2d a = p->vertices()[0].pos, b = p->vertices()[1].pos;
        const Vec2d want{110 * 0.254, 180 * 0.254};
        const Vec2d from{110 * 0.254, 160 * 0.254};
        if ((std::abs(a.x - want.x) < 1e-9 && std::abs(a.y - want.y) < 1e-9
             && std::abs(b.x - from.x) < 1e-9 && std::abs(b.y - from.y) < 1e-9)
            || (std::abs(b.x - want.x) < 1e-9 && std::abs(b.y - want.y) < 1e-9
                && std::abs(a.x - from.x) < 1e-9 && std::abs(a.y - from.y) < 1e-9))
            pinEndsAtWire = true;
    }
    REQUIRE(pinEndsAtWire);
}

TEST_CASE("SchDoc: garbage and non-schematics are refused, not half-read", "[schdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    const QString text = writeTemp(dir, "notaschematic.SchDoc", "RECORD=27|X1=0\n");
    REQUIRE_FALSE(looksLikeSchDoc(text));
    REQUIRE_FALSE(importSchDoc(text).ok);

    QByteArray lying = wrapInCfb(buildStream(goldenRecords(), 4));
    lying[0] = char(0x00); // break the OLE2 magic
    const QString broken = writeTemp(dir, "broken.SchDoc", lying);
    REQUIRE_FALSE(looksLikeSchDoc(broken));
    REQUIRE_FALSE(importSchDoc(broken).ok);

    REQUIRE_FALSE(importSchDoc(dir.path() + QStringLiteral("/missing.SchDoc")).ok);
}

TEST_CASE("SchDoc: real Altium sheets on this machine", "[schdoc]")
{
    if (!haveRef()) {
        WARN("no Altium reference sheets under " << kSchRef << " — SKIP");
        return;
    }

    SECTION("S5M0PCBA1 — counts and page")
    {
        const SchDocImportResult r = importSchDoc(ref("S5M0PCBA1.SchDoc"));
        REQUIRE(r.ok);
        REQUIRE(r.error.isEmpty());
        REQUIRE(r.records == 1781);
        REQUIRE(r.components == 44);
        REQUIRE(r.pins == 172);
        // SHEETSTYLE 6 ("B") = 1500 x 950 units of 0.254 mm.
        REQUIRE(r.sheetSize.contains(QStringLiteral("381.0")));
        REQUIRE(r.sheetSize.contains(QStringLiteral("241.3")));
        REQUIRE(r.document->entityCount() == 1062);
        REQUIRE(r.document->layers().size() == 5);
    }

    SECTION("S5M0PCBB1 — second sheet, different component set")
    {
        const SchDocImportResult r = importSchDoc(ref("S5M0PCBB1.SchDoc"));
        REQUIRE(r.ok);
        REQUIRE(r.records == 1399);
        REQUIRE(r.components == 36);
        REQUIRE(r.pins == 203);
    }

    // THE semantic test: Altium's pin LOCATION is the point where the pin
    // leaves the symbol body; the electrical end is LOCATION + direction *
    // PINLENGTH. Measured against the sheets themselves, 122 and 132 pin tips
    // land exactly on a wire vertex / label anchor / junction, and ZERO pins
    // connect at LOCATION. Any importer that gets the direction wrong scores 0
    // here; one that forgets PINLENGTH scores 0 too.
    SECTION("pin tips — not LOCATION — are the connection points")
    {
        struct Sheet {
            const char* file;
            int pins;
            int expectTipsOnPoint;
        };
        const Sheet sheets[] = {{"S5M0PCBA1.SchDoc", 172, 122},
                                {"S5M0PCBB1.SchDoc", 203, 132}};
        for (const Sheet& s : sheets) {
            const SchDocImportResult r = importSchDoc(ref(s.file));
            REQUIRE(r.ok);

            std::vector<Vec2d> points;
            std::vector<std::pair<Vec2d, Vec2d>> pins; // (body end, tip)
            for (const EntityId id : r.document->drawOrder()) {
                const Entity* e = r.document->entity(id);
                const QString role = e->extra().value(QStringLiteral("sch.role")).toString();
                if (role.isEmpty())
                    continue;
                if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
                    if (role == QLatin1String("wire") || role == QLatin1String("busentry"))
                        for (const PolyVertex& v : p->vertices())
                            points.push_back(v.pos);
                    else if (role == QLatin1String("pin") && p->vertices().size() == 2)
                        pins.emplace_back(p->vertices()[0].pos, p->vertices()[1].pos);
                } else if (const auto* c = dynamic_cast<const CircleEntity*>(e)) {
                    if (role == QLatin1String("junction"))
                        points.push_back(c->center());
                } else if (e->extra().contains(QStringLiteral("sch.connx"))) {
                    points.push_back(Vec2d{
                        e->extra().value(QStringLiteral("sch.connx")).toDouble(),
                        e->extra().value(QStringLiteral("sch.conny")).toDouble()});
                }
            }

            const auto hits = [&points](const std::vector<Vec2d>& pts) {
                int n = 0;
                for (const Vec2d& t : pts)
                    for (const Vec2d& p : points)
                        if (std::abs(p.x - t.x) < 1e-6 && std::abs(p.y - t.y) < 1e-6) {
                            ++n;
                            break;
                        }
                return n;
            };
            std::vector<Vec2d> tips, bodyEnds;
            for (const auto& [body, tip] : pins) {
                tips.push_back(tip);
                bodyEnds.push_back(body);
            }
            INFO(s.file);
            REQUIRE(int(pins.size()) == s.pins);
            REQUIRE(hits(tips) == s.expectTipsOnPoint);
            REQUIRE(hits(bodyEnds) == 0);
        }
    }

    SECTION("a 132-component DDR3 sheet from the training corpus")
    {
        if (!QFileInfo::exists(ref("ddr3.SchDoc"))) {
            WARN("ddr3.SchDoc not linked — SKIP");
            return;
        }
        const SchDocImportResult r = importSchDoc(ref("ddr3.SchDoc"));
        REQUIRE(r.ok);
        REQUIRE(r.records == 9776);
        REQUIRE(r.components == 132);
        REQUIRE(r.pins == 1260);
        REQUIRE(r.document->entityCount() > 5000);
    }
}
