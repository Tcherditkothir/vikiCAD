#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <cstring>

#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTemporaryDir>
#include <QVector>

#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "doc/GerberRole.h"
#include "io/PcbDocIo.h"
#include "pcb/ObjectTypes.h"
#include "pcb/Polygon.h"
#include "io/altium/Cfb.h"

// S5 — the Altium .PcbDoc container and record framing, on BYTES BUILT HERE.
//
// The fixture below is a real MS-CFB document (header, FAT, directory with a
// storage per record type, mini stream) whose streams are real PcbDoc record
// runs: u32 length + ASCII property records for Nets6 / Components6 /
// Polygons6, and type byte + length-prefixed sub-records for Pads6 / Tracks6.
// Nothing about the format is faked: the offsets asserted here are the ones
// KiCad 9.0.8's importer reads, and the real S5M0 boards
// (tests/test_pcb_netlist.cpp) land on the same numbers.
//
// Two properties are worth more than the counts themselves and are asserted
// explicitly:
//   * a stream addressed by BARE name is ambiguous in a .PcbDoc (several
//     storages own a stream called "Data"), so the reader must key by full
//     path — the fixture gives two storages a "Data" stream with different
//     content;
//   * every stream must be walked to its exact size, so the fixture's records
//     are written flush against the end of their stream.

using namespace viki;

namespace {

// 1 mil = 10 000 internal units.
constexpr int mil(int v) { return v * 10000; }

void put16(QByteArray& d, int o, quint16 v)
{
    d[o] = char(v & 0xFF);
    d[o + 1] = char((v >> 8) & 0xFF);
}

void put32(QByteArray& d, int o, quint32 v)
{
    for (int i = 0; i < 4; ++i)
        d[o + i] = char((v >> (8 * i)) & 0xFF);
}

void put64(QByteArray& d, int o, quint64 v)
{
    for (int i = 0; i < 8; ++i)
        d[o + i] = char((v >> (8 * i)) & 0xFF);
}

void putDouble(QByteArray& d, int o, double v)
{
    quint64 bits = 0;
    static_assert(sizeof(double) == sizeof(quint64), "IEEE-754 double expected");
    std::memcpy(&bits, &v, 8);
    put64(d, o, bits);
}

// One stream of the fixture: a storage name (empty = a stream at the root, the
// way "FileHeaderSix" and "FileHeader" live in a real .PcbDoc) and its bytes.
struct StreamSpec {
    QString storage;
    QString name;
    QByteArray data;
};

// A minimal but valid MS-CFB document. Directory shape: the root's child link
// starts a sibling chain of top-level entries; a storage in that chain points at
// its own stream through its child link, and a stream at the root is a member of
// the chain itself. The links do not have to form a balanced red-black tree for
// a reader that only walks them, but they ARE linked — the storage/stream
// association is exercised, not bypassed.
QByteArray buildCfb(const QVector<StreamSpec>& specs)
{
    struct Entry {
        QString name;
        int type = 2; // 1 storage, 2 stream, 5 root
        quint32 right = 0xFFFFFFFF;
        quint32 child = 0xFFFFFFFF;
        quint32 start = 0xFFFFFFFF;
        quint64 size = 0;
    };
    QVector<Entry> entries;
    entries.append(Entry{QStringLiteral("Root Entry"), 5});
    QVector<int> top; // root's children, chained by `right`

    for (const StreamSpec& s : specs) {
        if (s.storage.isEmpty()) {
            entries.append(Entry{s.name, 2, 0xFFFFFFFF, 0xFFFFFFFF, 0, quint64(s.data.size())});
            top.append(entries.size() - 1);
            continue;
        }
        const int storage = entries.size();
        entries.append(Entry{s.storage, 1});
        entries.append(Entry{s.name, 2, 0xFFFFFFFF, 0xFFFFFFFF, 0, quint64(s.data.size())});
        entries[storage].child = quint32(entries.size() - 1);
        top.append(storage);
    }
    for (int k = 0; k + 1 < top.size(); ++k)
        entries[top.at(k)].right = quint32(top.at(k + 1));
    entries[0].child = quint32(top.first());

    // Mini stream: every stream here is under the 4096-byte cutoff, so all of
    // them live in 64-byte mini sectors, exactly like the real boards' small
    // streams.
    QByteArray mini;
    int specIndex = 0;
    for (int i = 0; i < entries.size(); ++i) {
        if (entries.at(i).type != 2)
            continue;
        Entry& e = entries[i];
        e.start = quint32(mini.size() / 64);
        mini += specs.at(specIndex++).data;
        while (mini.size() % 64)
            mini.append('\0');
    }
    const int miniSectors = int(mini.size() / 64);
    const int miniStreamSectors = std::max(1, int((mini.size() + 511) / 512));

    const int dirSectors = int((entries.size() + 3) / 4);
    const int total = 1 + dirSectors + 1 + miniStreamSectors;
    QByteArray doc(512 * (1 + total), '\0'); // + the 512-byte header

    const uchar magic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    for (int i = 0; i < 8; ++i)
        doc[i] = char(magic[i]);
    put16(doc, 0x18, 0x003E);
    put16(doc, 0x1A, 3);
    put16(doc, 0x1C, 0xFFFE);
    put16(doc, 0x1E, 9); // 512-byte sectors
    put16(doc, 0x20, 6); // 64-byte mini sectors
    put32(doc, 0x2C, 1);              // FAT sectors
    put32(doc, 0x30, 1);             // directory starts at sector 1
    put32(doc, 0x38, 4096);          // mini stream cutoff
    put32(doc, 0x3C, quint32(1 + dirSectors)); // mini FAT
    put32(doc, 0x40, 1);
    put32(doc, 0x44, 0xFFFFFFFE);    // no DIFAT chain
    put32(doc, 0x48, 0);
    put32(doc, 0x4C, 0);            // FAT lives in sector 0
    for (int i = 1; i < 109; ++i)
        put32(doc, 0x4C + 4 * i, 0xFFFFFFFF);

    // FAT (sector 0).
    const int fat = 512;
    for (int i = 0; i < 128; ++i)
        put32(doc, fat + 4 * i, 0xFFFFFFFF);
    put32(doc, fat, 0xFFFFFFFD); // the FAT itself
    for (int i = 0; i < dirSectors; ++i)
        put32(doc, fat + 4 * (1 + i), i + 1 < dirSectors ? quint32(2 + i) : 0xFFFFFFFE);
    put32(doc, fat + 4 * (1 + dirSectors), 0xFFFFFFFE); // mini FAT: one sector
    for (int i = 0; i < miniStreamSectors; ++i)
        put32(doc, fat + 4 * (2 + dirSectors + i),
              i + 1 < miniStreamSectors ? quint32(3 + dirSectors + i) : 0xFFFFFFFE);

    // Directory.
    const int dir = 1024;
    for (int i = 0; i < entries.size(); ++i) {
        const int off = dir + 128 * i;
        const Entry& e = entries.at(i);
        const int chars = int(e.name.size());
        for (int k = 0; k < chars && k < 31; ++k)
            put16(doc, off + 2 * k, quint16(e.name.at(k).unicode()));
        put16(doc, off + 64, quint16(2 * (chars + 1)));
        doc[off + 66] = char(e.type);
        doc[off + 67] = char(1); // black
        put32(doc, off + 68, 0xFFFFFFFF); // left
        put32(doc, off + 72, e.right);
        put32(doc, off + 76, e.child);
        put32(doc, off + 116, e.start);
        put64(doc, off + 120, e.size);
    }

    // Mini FAT (one sector).
    const int miniFat = 512 * (2 + dirSectors); // sector index 1 + dirSectors
    for (int i = 0; i < 128; ++i)
        put32(doc, miniFat + 4 * i, 0xFFFFFFFF);
    for (int i = 0; i < miniSectors; ++i)
        put32(doc, miniFat + 4 * i, i + 1 < miniSectors ? quint32(i + 1) : 0xFFFFFFFE);

    // The root entry's Start/Size ARE the mini stream (MS-CFB §2.6): a reader
    // that does not set them here reads every small stream as empty.
    put32(doc, dir + 116, quint32(2 + dirSectors));
    put64(doc, dir + 120, quint64(mini.size()));

    // Mini stream content.
    const int miniStart = 512 * (3 + dirSectors); // sector index 2 + dirSectors
    for (int i = 0; i < mini.size(); ++i)
        doc[miniStart + i] = mini.at(i);
    return doc;
}

QByteArray asciiRecord(const QByteArray& body)
{
    QByteArray rec;
    QByteArray len(4, '\0');
    rec.append(len);
    rec.append(body);
    rec.append('\0');
    put32(rec, 0, quint32(rec.size() - 4));
    return rec;
}

QByteArray withLength(const QByteArray& payload)
{
    QByteArray out(4, '\0');
    put32(out, 0, quint32(payload.size()));
    out.append(payload);
    return out;
}

// Pads6: type 2, sub-record 1 = designator, 5 = size & shape (171 bytes in the
// reference files), 6 = per-layer sizes (absent in these records).
QByteArray padRecord(const QByteArray& designator, int layer, int net, int component,
                     int x, int y, int w, int h, int shape)
{
    QByteArray sub1;
    sub1.append(char(designator.size()));
    sub1.append(designator);
    QByteArray sub5(171, '\0');
    sub5[0] = char(layer);
    put16(sub5, 3, quint16(net));
    put16(sub5, 7, quint16(component));
    put32(sub5, 13, quint32(x));
    put32(sub5, 17, quint32(y));
    put32(sub5, 21, quint32(w));
    put32(sub5, 25, quint32(h));
    put32(sub5, 45, 0); // hole size
    sub5[49] = char(shape);
    putDouble(sub5, 52, 0.0);

    QByteArray rec(1, char(2));
    rec.append(withLength(sub1));
    rec.append(withLength(QByteArray(1, '\0')));
    rec.append(withLength(QByteArray(5, '\0')));
    rec.append(withLength(QByteArray(1, '\0')));
    rec.append(withLength(sub5));
    rec.append(withLength(QByteArray()));
    return rec;
}

// Tracks6: type 4, one 49-byte sub-record (the length the reference files use).
QByteArray trackRecord(int layer, int net, int x1, int y1, int x2, int y2, int width)
{
    QByteArray sub(49, '\0');
    sub[0] = char(layer);
    put16(sub, 3, quint16(net));
    put32(sub, 13, quint32(x1));
    put32(sub, 17, quint32(y1));
    put32(sub, 21, quint32(x2));
    put32(sub, 25, quint32(y2));
    put32(sub, 29, quint32(width));
    return QByteArray(1, char(4)) + withLength(sub);
}

// Arcs6: type 1, one 60-byte sub-record. `a0`/`a1` are DEGREES in the file (a
// record whose end equals its start is a full circle), whatever the earlier
// reader assumed.
QByteArray arcRecord(int layer, int net, int cx, int cy, int radius, double a0, double a1,
                     int width)
{
    QByteArray sub(60, '\0');
    sub[0] = char(layer);
    put16(sub, 3, quint16(net));
    put32(sub, 13, quint32(cx));
    put32(sub, 17, quint32(cy));
    put32(sub, 21, quint32(radius));
    putDouble(sub, 25, a0);
    putDouble(sub, 33, a1);
    put32(sub, 41, quint32(width));
    return QByteArray(1, char(1)) + withLength(sub);
}

// Texts6: type 5, then TWO sub-records — the text object (240 bytes, the length
// both reference boards use) and the string (u8 length + characters).
QByteArray textRecord(int layer, int component, int x, int y, int height, double rotationDeg,
                      bool isDesignator, bool isComment, const QByteArray& text)
{
    QByteArray sub1(240, '\0');
    sub1[0] = char(layer);
    put16(sub1, 7, quint16(component));
    put32(sub1, 13, quint32(x));
    put32(sub1, 17, quint32(y));
    put32(sub1, 21, quint32(height));
    put16(sub1, 25, 1); // default stroke font
    putDouble(sub1, 27, rotationDeg);
    sub1[35] = 0;                          // not mirrored
    put32(sub1, 36, quint32(mil(10)));    // stroke width
    sub1[40] = char(isComment ? 1 : 0);
    sub1[41] = char(isDesignator ? 1 : 0);
    QByteArray sub2(1, char(text.size()));
    sub2.append(text);
    sub2.append('\0');
    return QByteArray(1, char(5)) + withLength(sub1) + withLength(sub2);
}

QByteArray pcbHeader() { return QByteArray("\x13\x00\x00\x00\x13PCB 6.0 Binary File", 27); }

// The fixture's one silkscreen text: the U1 designator, 2 mil above pad 1, on
// the top overlay, 0.762 mm high and turned 90 degrees. Position, height and
// rotation are the file's own — the point of the case below is that the reader
// no longer invents them from the component.
QByteArray fixtureDesignatorText()
{
    return textRecord(33, 0, mil(470), mil(740), mil(30), 90.0, true, false, "U1");
}

// The fixture board: two nets, one component, three pads (one without net) and
// two tracks (one net-less, i.e. artwork rather than copper).
QVector<StreamSpec> fixtureSpecs()
{
    QVector<StreamSpec> s;
    s.append({QString(), QStringLiteral("FileHeaderSix"), pcbHeader()});
    s.append({QStringLiteral("Nets6"), QStringLiteral("Data"),
              asciiRecord("|NAME=GND|") + asciiRecord("|NAME=+3V3|")});
    s.append({QStringLiteral("Components6"), QStringLiteral("Data"),
              asciiRecord("|SOURCEDESIGNATOR=U1|PATTERN=SOP8|X=500mil|Y=700mil|"
                          "ROTATION=90|LAYER=TOP|")});
    s.append({QStringLiteral("Pads6"), QStringLiteral("Data"),
              padRecord("1", 1, 0, 0, mil(500), mil(700), mil(60), mil(40), 2)
                  + padRecord("2", 1, 1, 0, mil(520), mil(700), mil(60), mil(60), 1)
                  + padRecord("3", 74, 0xFFFF, 0, mil(540), mil(700), mil(50), mil(50), 1)});
    s.append({QStringLiteral("Tracks6"), QStringLiteral("Data"),
              trackRecord(1, 0, mil(500), mil(700), mil(520), mil(700), mil(10))
                  + trackRecord(1, 0xFFFF, mil(560), mil(700), mil(580), mil(700), mil(10))});
    s.append({QStringLiteral("Polygons6"), QStringLiteral("Data"),
              asciiRecord("|NAME=71,78,68|NET=0|LAYER=TOP|")});
    // Two storages whose stream is called "Data" but whose content differs: the
    // bare name cannot tell them apart, the full path can.
    s.append({QStringLiteral("Texts6"), QStringLiteral("Data"), fixtureDesignatorText()});
    return s;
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

} // namespace

TEST_CASE("PcbDoc: the container is keyed by stream path, not by stream name", "[pcbdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = writeTemp(dir, "fixture.PcbDoc", buildCfb(fixtureSpecs()));

    QFile f(path);
    REQUIRE(f.open(QIODevice::ReadOnly));
    altium::Cfb cfb;
    QString error;
    REQUIRE(cfb.open(f.readAll(), error));
    REQUIRE(error.isEmpty());

    // "Data" is not a stream: it is six different streams.
    REQUIRE_FALSE(cfb.contains(QStringLiteral("Data")));
    REQUIRE(cfb.contains(QStringLiteral("Nets6/Data")));
    REQUIRE(cfb.contains(QStringLiteral("Pads6/Data")));
    REQUIRE(cfb.contains(QStringLiteral("Texts6/Data")));
    REQUIRE(cfb.contains(QStringLiteral("FileHeaderSix")));
    REQUIRE(cfb.stream(QStringLiteral("Texts6/Data")) == fixtureDesignatorText());
    REQUIRE(cfb.stream(QStringLiteral("FileHeaderSix")) == pcbHeader());
    REQUIRE(cfb.paths().size() == 7);
}

TEST_CASE("PcbDoc: a board reads back net for net, pad for pad", "[pcbdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = writeTemp(dir, "fixture.PcbDoc", buildCfb(fixtureSpecs()));

    REQUIRE(looksLikePcbDoc(path));
    const PcbDocImportResult r = importPcbDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.error.isEmpty());

    REQUIRE(r.stats.nets == 2);
    REQUIRE(r.stats.components == 1);
    REQUIRE(r.stats.pads == 3);
    REQUIRE(r.stats.padsWithoutNet == 1);
    REQUIRE(r.stats.tracks == 2);
    REQUIRE(r.stats.tracksWithNet == 1);
    REQUIRE(r.stats.vias == 0);
    REQUIRE(r.stats.regions == 0);
    REQUIRE(r.stats.polygons == 1);
    REQUIRE(r.stats.copperObjects == 1); // the net-less track is artwork, not copper
    REQUIRE(r.stats.drawings == 1);
    REQUIRE(r.stats.skipped == 0);
    REQUIRE(r.stats.texts == 1);
    REQUIRE(r.document != nullptr);

    // Units: 1/10 000 mil -> mm, and the extents are the COPPER, edges
    // included, net-less pads excluded. Pad 1 is a 60x40 mil rect at
    // (500,700) mil and pad 2 a 60 mil circle at (520,700): x runs 470..550 mil
    // and y starts at 670 mil. Pad 3 (540 mil, 50 mil circle) carries no net,
    // so it must NOT widen the copper extents.
    REQUIRE(r.stats.minX == Catch::Approx(470 * 0.0254).margin(1e-9));
    REQUIRE(r.stats.maxX == Catch::Approx(550 * 0.0254).margin(1e-9));
    REQUIRE(r.stats.minY == Catch::Approx(670 * 0.0254).margin(1e-9));

    // The tags the connectivity model reads.
    int pads = 0, netted = 0;
    for (const EntityId id : r.document->drawOrder()) {
        const Entity* e = r.document->entity(id);
        REQUIRE(e != nullptr);
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        ++pads;
        if (!x.value(QStringLiteral("pcb.net")).toString().isEmpty())
            ++netted;
        if (x.value(QStringLiteral("pcb.pad")).toString() == QLatin1String("1")) {
            REQUIRE(x.value(QStringLiteral("pcb.net")).toString() == QLatin1String("GND"));
            REQUIRE(x.value(QStringLiteral("pcb.comp")).toString() == QLatin1String("U1"));
        }
    }
    REQUIRE(pads == 3);
    REQUIRE(netted == 2);

    // The silkscreen text carries the FILE's own geometry: position, height,
    // rotation and layer come from Texts6. The earlier reader invented them —
    // designator at the component origin, 1.5 mm high, unrotated, on layer 33 —
    // which is what displaced every text on the S5M0 boards (4.7 mm on average
    // against the plotted .GTO, 15.3 mm worst).
    int textEntities = 0;
    for (const EntityId id : r.document->drawOrder()) {
        const Entity* e = r.document->entity(id);
        const auto* t = dynamic_cast<const TextEntity*>(e);
        if (!t)
            continue;
        ++textEntities;
        REQUIRE(t->text() == QStringLiteral("U1"));
        REQUIRE(t->position().x == Catch::Approx(470 * 0.0254).margin(1e-9));
        REQUIRE(t->position().y == Catch::Approx(740 * 0.0254).margin(1e-9));
        REQUIRE(t->height() == Catch::Approx(30 * 0.0254).margin(1e-9));
        REQUIRE(t->rotation() == Catch::Approx(M_PI / 2.0).margin(1e-12));
        const QJsonObject& x = e->extra();
        REQUIRE(x.value(QStringLiteral("pcb.role")).toString() == QLatin1String("designator"));
        REQUIRE(x.value(QStringLiteral("pcb.text")).toString() == QLatin1String("designator"));
        REQUIRE(x.value(QStringLiteral("pcb.comp")).toString() == QLatin1String("U1"));
        REQUIRE(x.value(QStringLiteral("pcb.layer")).toInt() == 33);
        const Layer* layer = r.document->layer(t->layerId());
        REQUIRE(layer != nullptr);
        REQUIRE(layer->name == QStringLiteral("PCB_Overlay_Top"));
    }
    REQUIRE(textEntities == 1);
}

TEST_CASE("PcbDoc: arc angles are degrees, and 0..360 is a full circle", "[pcbdoc]")
{
    // Arcs6 stores its angles in DEGREES. Both S5M0 boards carry only full
    // circles, written as (0, 360); read as radians that is 360 rad = 57 turns,
    // and the 16-segment polyline then cuts chords across the circle instead of
    // following it — a star, not a ring. The plotter is the judge: every one of
    // those records is a complete round outline in the .GTO/.GBO.
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    QVector<StreamSpec> specs = fixtureSpecs();
    specs.append({QStringLiteral("Arcs6"), QStringLiteral("Data"),
                  arcRecord(33, 0xFFFF, mil(600), mil(700), mil(40), 0.0, 360.0, mil(8))});
    const QString path = writeTemp(dir, "arcs.PcbDoc", buildCfb(specs));

    const PcbDocImportResult r = importPcbDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.stats.arcs == 1);
    REQUIRE(r.stats.arcsWithNet == 0);

    const double cx = 600 * 0.0254, cy = 700 * 0.0254, radius = 40 * 0.0254;
    int found = 0;
    for (const EntityId id : r.document->drawOrder()) {
        const Entity* e = r.document->entity(id);
        if (!e || e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("arc"))
            continue;
        const auto* poly = dynamic_cast<const PolylineEntity*>(e);
        REQUIRE(poly != nullptr);
        REQUIRE(poly->vertices().size() == 17); // 16 segments + the closing point
        REQUIRE(poly->width() == Catch::Approx(8 * 0.0254).margin(1e-9));
        for (const PolyVertex& v : poly->vertices())
            REQUIRE(std::hypot(v.pos.x - cx, v.pos.y - cy) == Catch::Approx(radius).margin(1e-9));
        // A full turn closes on itself: the last point is the first one.
        REQUIRE(poly->vertices().front().pos.x == Catch::Approx(poly->vertices().back().pos.x)
                                                               .margin(1e-9));
        REQUIRE(poly->vertices().front().pos.y == Catch::Approx(poly->vertices().back().pos.y)
                                                               .margin(1e-9));
        ++found;
    }
    REQUIRE(found == 1);
}

TEST_CASE("PcbDoc: refusals name what the file actually is", "[pcbdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());

    SECTION("not a compound document at all")
    {
        const QString path = writeTemp(dir, "plain.PcbDoc", QByteArray(4096, 'x'));
        REQUIRE_FALSE(looksLikePcbDoc(path));
        const PcbDocImportResult r = importPcbDoc(path);
        REQUIRE_FALSE(r.ok);
        REQUIRE(r.error.contains(QStringLiteral("OLE2")));
    }

    SECTION("a compound document that is a schematic, not a board")
    {
        QVector<StreamSpec> specs;
        specs.append({QString(), QStringLiteral("FileHeader"),
                      QByteArray("|HEADER=Schematic Capture Binary File|")});
        const QString path = writeTemp(dir, "sheet.PcbDoc", buildCfb(specs));
        REQUIRE_FALSE(looksLikePcbDoc(path));
        const PcbDocImportResult r = importPcbDoc(path);
        REQUIRE_FALSE(r.ok);
        REQUIRE(r.error.contains(QStringLiteral("not an Altium PCB")));
    }

    SECTION("a board whose Nets6 framing is broken is reported, not read past")
    {
        QVector<StreamSpec> specs = fixtureSpecs();
        specs[1].data = QByteArray("\xFF\xFF\x00\x00|NAME=GND|"); // length past the end
        const QString path = writeTemp(dir, "broken.PcbDoc", buildCfb(specs));
        const PcbDocImportResult r = importPcbDoc(path);
        REQUIRE(r.ok); // the pads and the artwork are still readable
        REQUIRE(r.stats.nets == 0);
        REQUIRE_FALSE(r.warnings.isEmpty());
        REQUIRE(r.warnings.first().contains(QStringLiteral("Nets6")));
    }
}

// E1 — the layer list IS the board stack.
//
// The PCB canvas has no private palette and no private ordering: it paints
// the layers of the document, in their paint rank, in their colour. That is
// only a "PCB view" if the reader gives it a stack that means something, so
// the contract is asserted here rather than left to a screenshot:
//   * no phantom "0" layer survives the import, and the current layer is the
//     top copper (new objects land on the board, not on residue);
//   * copper/silk/mask/drill colours are the CAM palette of doc/GerberRole.h,
//     so a board opened as .PcbDoc and the same board opened as a Gerber kit
//     read the same way;
//   * bottom copper paints under top copper, which paints under silk: the
//     list reads outermost-first and the picture follows it.
TEST_CASE("PcbDoc: the layer list is the board stack, in the CAM palette", "[pcbdoc]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = writeTemp(dir, "fixture.PcbDoc", buildCfb(fixtureSpecs()));
    const PcbDocImportResult r = importPcbDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.document != nullptr);
    Document& doc = *r.document;

    // No residue: the constructor's layer "0" is dropped, so every row of the
    // Layers panel is a named board layer.
    for (const Layer& l : doc.layers())
        REQUIRE(l.name != QStringLiteral("0"));

    const Layer* top = doc.layerByName(QStringLiteral("PCB_Cu_Top"));
    const Layer* silkTop = doc.layerByName(QStringLiteral("PCB_Overlay_Top"));
    REQUIRE(top != nullptr);
    REQUIRE(silkTop != nullptr);

    // A PCB session starts on the top side.
    REQUIRE(doc.currentLayer() == top->id);

    // Coherence with the CAM palette: copper and silk are the SAME colours the
    // Gerber role assignment uses (one palette, two importers).
    const GerberRoleSpec* roleTop = findGerberRole(QStringLiteral("Copper-Top"));
    const GerberRoleSpec* roleSilk = findGerberRole(QStringLiteral("Silk"));
    REQUIRE(roleTop != nullptr);
    REQUIRE(roleSilk != nullptr);
    REQUIRE(top->rgb == roleTop->rgb);
    REQUIRE(silkTop->rgb == roleSilk->rgb);

    // Paint order = physical stack: copper first, silk above it.
    REQUIRE(top->rank < silkTop->rank);

    // This fixture is top-side only — a bottom-side row exists only when the
    // board has ink there, which is the importer's contract. The two-sided
    // case (bottom copper under top copper, bottom silk a different ink and
    // painted below the top side) is asserted on the real S5M0PCBB1 in
    // tests/test_pcb_netlist.cpp, where such a board is available.
    if (const Layer* bottom = doc.layerByName(QStringLiteral("PCB_Cu_Bottom"))) {
        const GerberRoleSpec* roleBottom = findGerberRole(QStringLiteral("Copper-Bottom"));
        REQUIRE(roleBottom != nullptr);
        REQUIRE(bottom->rgb == roleBottom->rgb);
        REQUIRE(bottom->rank < top->rank);
    }
    if (const Layer* silkBottom = doc.layerByName(QStringLiteral("PCB_Overlay_Bottom"))) {
        REQUIRE(silkBottom->rgb != silkTop->rgb);
        REQUIRE(silkBottom->rank < top->rank);
    }
}

// E1 — the five object families of PCBVIS are GROUPS over the reader's own
// pcb.role vocabulary. Getting this mapping wrong hides the wrong ink: an arc
// is routed copper (the 16-segment polyline of a curved track), and a fill is
// copper area, so both must follow their family and not fall through.
TEST_CASE("PCB object families group the reader's roles, not new tags", "[pcb][types]")
{
    REQUIRE(pcb::kindOfRole(QStringLiteral("track")) == pcb::ObjKind::Tracks);
    REQUIRE(pcb::kindOfRole(QStringLiteral("arc")) == pcb::ObjKind::Tracks);
    REQUIRE(pcb::kindOfRole(QStringLiteral("via")) == pcb::ObjKind::Vias);
    REQUIRE(pcb::kindOfRole(QStringLiteral("pad")) == pcb::ObjKind::Pads);
    REQUIRE(pcb::kindOfRole(QStringLiteral("text")) == pcb::ObjKind::Texts);
    REQUIRE(pcb::kindOfRole(QStringLiteral("designator")) == pcb::ObjKind::Texts);
    REQUIRE(pcb::kindOfRole(QStringLiteral("comment")) == pcb::ObjKind::Texts);
    REQUIRE(pcb::kindOfRole(QStringLiteral("fill")) == pcb::ObjKind::Regions);
    REQUIRE(pcb::kindOfRole(QStringLiteral("region")) == pcb::ObjKind::Regions);
    REQUIRE(pcb::kindOfRole(QStringLiteral("region_hole")) == pcb::ObjKind::Regions);
    // An unknown role belongs to no family: hiding a family must never be a
    // way to lose an object the reader did not classify.
    REQUIRE(pcb::kindOfRole(QStringLiteral("mystery")) == pcb::ObjKind::None);
    REQUIRE(pcb::kindOfRole(QString()) == pcb::ObjKind::None);

    // Tokens round-trip, and the command's case-insensitive parser accepts the
    // short forms a human types.
    for (const pcb::ObjKind k : {pcb::ObjKind::Tracks, pcb::ObjKind::Vias,
                                 pcb::ObjKind::Pads, pcb::ObjKind::Texts,
                                 pcb::ObjKind::Regions}) {
        const QString token = QString::fromLatin1(pcb::kindToken(k));
        REQUIRE(pcb::kindFromToken(token) == k);
        REQUIRE(pcb::kindFromToken(token.toUpper()) == k);
    }
    REQUIRE(pcb::kindFromToken(QStringLiteral("TRACK")) == pcb::ObjKind::Tracks);
    REQUIRE(pcb::kindFromToken(QStringLiteral("Arcs")) == pcb::ObjKind::Tracks);
    REQUIRE(pcb::kindFromToken(QStringLiteral("silk")) == pcb::ObjKind::Texts);
    REQUIRE(pcb::kindFromToken(QStringLiteral("holes")) == pcb::ObjKind::None);
}

// E1 — the two-sided reference board, where the bottom half of the stack is
// real. This is the case the synthetic fixture cannot carry (it has top ink
// only): S5M0PCBB1 has bottom copper and bottom silk, and the canvas has to
// tell them from the top side at a glance — different ink, painted below.
TEST_CASE("PcbDoc: S5M0PCBB1 opens as a two-sided stack, every layer distinct",
          "[pcbdoc]")
{
    const QString path = QStringLiteral("/home/lex/computer/pcbdoc-ref/S5M0PCBB1.PcbDoc");
    if (!QFileInfo::exists(path))
        SKIP("reference board absent: " << path.toStdString());
    const PcbDocImportResult r = importPcbDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.document != nullptr);
    Document& doc = *r.document;

    const Layer* top = doc.layerByName(QStringLiteral("PCB_Cu_Top"));
    const Layer* bottom = doc.layerByName(QStringLiteral("PCB_Cu_Bottom"));
    const Layer* silkTop = doc.layerByName(QStringLiteral("PCB_Overlay_Top"));
    const Layer* silkBottom = doc.layerByName(QStringLiteral("PCB_Overlay_Bottom"));
    REQUIRE(top != nullptr);
    REQUIRE(bottom != nullptr);
    REQUIRE(silkTop != nullptr);
    REQUIRE(silkBottom != nullptr);
    REQUIRE(doc.currentLayer() == top->id);

    const GerberRoleSpec* roleBottom = findGerberRole(QStringLiteral("Copper-Bottom"));
    REQUIRE(roleBottom != nullptr);
    REQUIRE(bottom->rgb == roleBottom->rgb);
    REQUIRE(bottom->rank < top->rank);   // bottom copper paints first
    REQUIRE(top->rank < silkTop->rank);  // top silk paints last of the two
    REQUIRE(silkBottom->rgb != silkTop->rgb);
    REQUIRE(silkBottom->rank < top->rank); // far side under the near side

    // The Layers panel is a stack of rows: two rows that look alike are a row
    // the user will click by mistake. On this board no two layers share a
    // swatch.
    QSet<quint32> colours;
    for (const Layer& l : doc.layers())
        colours.insert(l.rgb);
    REQUIRE(int(colours.size()) == int(doc.layers().size()));
    // The stack the board's own streams name. The assertion is "this board's
    // layers are all there and each row is distinguishable", not a frozen
    // snapshot of how many rows a reader version creates: PCB-IMPORT-PASTE made
    // the four mask families exist (paste 35/36, solder 37/38, because the pads
    // carry openings on them), which is why this board went from 11 rows to 15.
    for (const char* name : {"PCB_Cu_Top", "PCB_Cu_Bottom", "PCB_Overlay_Top",
                             "PCB_Overlay_Bottom", "PCB_Multi", "PCB_KeepOut",
                             "PCB_Paste_Top", "PCB_Paste_Bottom", "PCB_Solder_Top",
                             "PCB_Solder_Bottom"})
        REQUIRE(doc.layerByName(QString::fromLatin1(name)) != nullptr);
    REQUIRE(doc.layers().size() == 15); // 2 copper + 2 silk + Multi + KeepOut + 5 Mech
                                        // + 4 mask (paste/solder × 2 sides)

    // PCB-IMPORT-PASTE — the same four openings, on the second reference board.
    // 171 = 88 top-side + 83 bottom-side pads carry a paste opening, and all 223
    // pads carry a solder-mask one (88 + 83 side pads + 52 through pads): the kit's
    // own .GTP/.GBP/.GTS/.GBS carry 88, 83, 140 = 88 + 52 and 135 = 83 + 52.
    REQUIRE(r.stats.pasteOpenings == 171);
    REQUIRE(r.stats.solderOpenings == 223);
    REQUIRE(r.stats.maskOpeningsDropped == 0); // no cancelled opening on this board
}

// ------------------------------------------------- PCB-A4 — a pour's outline
//
// The 293 pour entities of S5M0PCBA1 come from Regions6, and for two years the
// reader took the pour's NAME, NET and LAYER from Polygons6 and threw the
// OUTLINE away. It was in the record all along: VX0..VX12 / VY0..VY12 in mil,
// KINDn = 0 (a straight segment n→n+1), the 13th vertex closing the 12th. This
// case reads that back and says what a Ring is: the file's 13th vertex is NOT
// kept (pcb/Polygon.h — a Ring does not repeat its first point), so the ring has
// 12 vertices and the assertion below fails loudly if the closure comes back.
TEST_CASE("PcbDoc: a poured zone's outline is read from Polygons6 and named", "[pcbdoc][pcb][ref]")
{
    const QString path = QStringLiteral("/home/lex/computer/pcbdoc-ref/S5M0PCBA1.PcbDoc");
    if (!QFileInfo::exists(path))
        SKIP("reference board absent: " << path.toStdString());

    const PcbDocImportResult r = importPcbDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.document != nullptr);
    const Document& doc = *r.document;

    // Two records, two outlines, two names — and nothing refused.
    CHECK(r.stats.polygons == 2);
    CHECK(r.stats.polygonContours == 2);
    CHECK(r.stats.polygonArcs == 0);
    CHECK(r.stats.polygonsFiled == 2);
    CHECK(pcb::zoneNames(doc) == QStringList{QStringLiteral("Z1"), QStringLiteral("Z2")});

    const pcb::Ring top = pcb::zoneContour(doc, QStringLiteral("Z1"));
    const pcb::Ring bottom = pcb::zoneContour(doc, QStringLiteral("Z2"));
    REQUIRE_FALSE(top.empty());
    REQUIRE_FALSE(bottom.empty());

    // THIRTEEN vertices are in the record, TWELVE in the ring: the file closes
    // the loop by repeating its first point, and keeping that duplicate would
    // give a zone a degenerate edge the user cannot see.
    REQUIRE(top.size() == 12);
    REQUIRE(bottom.size() == 12);
    for (size_t i = 1; i < top.size(); ++i)
        CHECK_FALSE(nearEqual(top[i], top.front(), 1e-9));

    // The layers the two records state, and the net they both pour.
    CHECK(pcb::zoneLayer(doc, QStringLiteral("Z1")) == 1);   // LAYER=TOP
    CHECK(pcb::zoneLayer(doc, QStringLiteral("Z2")) == 32);  // LAYER=BOTTOM
    CHECK(pcb::zoneNet(doc, QStringLiteral("Z1")) == QLatin1String("GND"));
    CHECK(pcb::zoneNet(doc, QStringLiteral("Z2")) == QLatin1String("GND"));

    // The geometry the record states, in mm: 90 x 50 mm, signed area -3756 mm²
    // (the ring winds clockwise, which is why the sign is negative).
    CHECK(top.front().x == Catch::Approx(175.00000306).margin(1e-6));
    CHECK(top.front().y == Catch::Approx(36.00000166).margin(1e-6));
    double minX = top.front().x, maxX = top.front().x, minY = top.front().y, maxY = top.front().y;
    for (const Vec2d& p : top) {
        minX = std::min(minX, p.x);
        maxX = std::max(maxX, p.x);
        minY = std::min(minY, p.y);
        maxY = std::max(maxY, p.y);
    }
    CHECK(maxX - minX == Catch::Approx(90.0).margin(1e-4));
    CHECK(maxY - minY == Catch::Approx(50.0).margin(1e-4));
    CHECK(pcb::ringArea(top) == Catch::Approx(-3756.0).margin(0.01));

    // A name is not a claim of ownership: both zones say whose copper they are.
    CHECK(pcb::zoneIsImported(doc, QStringLiteral("Z1")));
    CHECK(pcb::zoneIsImported(doc, QStringLiteral("Z2")));
    CHECK(pcb::zoneEntities(doc, QStringLiteral("Z1")).size() == 174);  // 3 islands + 171 holes
    CHECK(pcb::zoneEntities(doc, QStringLiteral("Z2")).size() == 114);  // 11 islands + 103 holes

    // The contour rides on the FIRST `region` of each pour and nowhere else, so a
    // zone has exactly one outline whatever its number of islands.
    int topContours = 0;
    int bottomContours = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        REQUIRE(e != nullptr);
        const QJsonObject& x = e->extra();
        if (!x.contains(QStringLiteral("pcb.zone.contour")))
            continue;
        const QString zone = x.value(QStringLiteral("pcb.zone")).toString();
        CHECK(x.value(QStringLiteral("pcb.role")).toString() == QLatin1String("region"));
        if (zone == QLatin1String("Z1"))
            ++topContours;
        else if (zone == QLatin1String("Z2"))
            ++bottomContours;
    }
    CHECK(topContours == 1);
    CHECK(bottomContours == 1);

    // The five net-less Regions6 drawings are not pours of any polygon: they stay
    // unnamed, without an outline, and the reader says so by counting them.
    CHECK(pcb::importedPourCount(doc) == 5);
    CHECK(pcb::importedPourCount(doc, QStringLiteral("GND")) == 0);
}

// A record whose outline states an ARC (KINDn != 0) cannot become a Ring: the
// reader refuses that outline BY NAME — the pour keeps the fill the file states
// and gains no zone — instead of drawing a chord through the curve.
TEST_CASE("PcbDoc: a poured zone outlined with an arc is refused by name", "[pcbdoc][pcb]")
{
    QVector<StreamSpec> s;
    s.append({QString(), QStringLiteral("FileHeaderSix"), pcbHeader()});
    s.append({QStringLiteral("Nets6"), QStringLiteral("Data"), asciiRecord("|NAME=GND|")});
    s.append({QStringLiteral("Polygons6"), QStringLiteral("Data"),
              asciiRecord("|NAME=71,78,68|NET=0|LAYER=TOP|KIND0=0|VX0=0mil|VY0=0mil|"
                          "KIND1=1|VX1=100mil|VY1=0mil|KIND2=0|VX2=100mil|VY2=100mil|"
                          "KIND3=0|VX3=0mil|VY3=100mil|KIND4=0|VX4=0mil|VY4=0mil|")});

    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString path = writeTemp(dir, "arcpour.PcbDoc", buildCfb(s));
    const PcbDocImportResult r = importPcbDoc(path);
    REQUIRE(r.ok);
    REQUIRE(r.document != nullptr);

    CHECK(r.stats.polygons == 1);
    CHECK(r.stats.polygonContours == 0);
    CHECK(r.stats.polygonArcs == 1);
    CHECK(pcb::zoneNames(*r.document).isEmpty());
    bool named = false;
    for (const QString& w : r.warnings)
        if (w.contains(QStringLiteral("states 1 arc segment(s) — its outline is not a ring of "
                                      "straight lines")))
            named = true;
    CHECK(named);
}
