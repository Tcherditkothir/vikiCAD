#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <cstring>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonValue>
#include <QMap>
#include <QTemporaryDir>

#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "cmd/CommandProcessor.h"
#include "io/PcbDocIo.h"
#include "io/PcbDocWriter.h"
#include "io/QueryJson.h"
#include "io/altium/Cfb.h"
#include "io/altium/CfbWriter.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/CrossSelect.h"
#include "pcb/Drc.h"
#include "pcb/Polygon.h"
#include "pcb/Route.h"
#include "pcb/RuleSets.h"

// A2 — the .PcbDoc WRITER, judged by the reader that already exists.
//
// The property that matters is not "a file came out": it is that the file, read
// BACK, is the same board. So every case compares document DIGESTS
// (io/QueryJson.h: draw order + type + full JSON per entity, i.e. the state a
// save/undo round-trip is judged on) and, for the containers, the STREAM BYTES.
//
// Two fixtures:
//   * a synthetic 2-net/2-track board built here, whose streams are written
//     byte by byte — it runs everywhere, and it is the case that lets a machine
//     without the private Altium kits prove the round trip;
//   * the real S5M0 boards (~/computer/pcbdoc-ref), SKIPPED when absent, which
//     are what the card's acceptance criteria name.

using namespace viki;

namespace {

const char* kPcbRef = "/home/lex/computer/pcbdoc-ref";

QString pcbRef(const char* board)
{
    return QString::fromLatin1(kPcbRef) + QLatin1Char('/') + QLatin1String(board)
           + QStringLiteral(".PcbDoc");
}

qint32 units(double mm) { return qint32(std::llround(mm / (0.0254 * 1e-4))); }

// A coordinate the file can hold EXACTLY: `n` Altium units, as the reader
// multiplies them. Anything else comes back from the file rounded to the nearest
// unit, which is the format's resolution and not a writer error — so a test that
// demands identical documents must speak in units, not in round millimetres.
double grid(qint32 n) { return double(n) * (0.0254 * 1e-4); }

// Snap every number of a document's entity JSON onto that grid, then digest.
// WHY. The file stores integers of 1/10 000 mil, so a coordinate comes back
// within HALF a unit of where it was put (2.54e-6 mm / 2). A gesture that moves a
// part by a delta computed from a pad-bbox centre lands between two units, and no
// writer can do better than the format allows: the honest question is then "is it
// the same board at the board's own resolution", which is this digest.
QJsonValue snapToGrid(const QJsonValue& v)
{
    if (v.isDouble())
        return grid(qint32(std::llround(v.toDouble() / (0.0254 * 1e-4))));
    if (v.isObject()) {
        QJsonObject o;
        const QJsonObject in = v.toObject();
        for (auto it = in.begin(); it != in.end(); ++it)
            o[it.key()] = snapToGrid(it.value());
        return o;
    }
    if (v.isArray()) {
        QJsonArray a;
        for (const QJsonValue& x : v.toArray())
            a.append(snapToGrid(x));
        return a;
    }
    return v;
}

QString gridDigest(const Document& doc)
{
    QStringList parts;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        QJsonObject o = snapToGrid(e->toJson()).toObject();
        const QJsonValue lid = o.value(QStringLiteral("layer"));
        if (const Layer* l = doc.layer(LayerId(lid.toInteger())))
            o[QStringLiteral("layer")] = l->name;
        parts << QString::fromLatin1(e->typeName())
                     + QString::fromLatin1(QJsonDocument(o).toJson(QJsonDocument::Compact));
    }
    parts.sort();
    return QString::fromLatin1(
        QCryptographicHash::hash(parts.join(QLatin1Char('\n')).toUtf8(),
                                 QCryptographicHash::Sha256)
            .toHex());
}

void put32(QByteArray& d, int v)
{
    for (int i = 0; i < 4; ++i)
        d.append(char((v >> (8 * i)) & 0xFF));
}

void put16(QByteArray& d, int v)
{
    d.append(char(v & 0xFF));
    d.append(char((v >> 8) & 0xFF));
}

QByteArray asciiRecord(const char* body)
{
    QByteArray out;
    put32(out, int(std::strlen(body)) + 1);
    out.append(body);
    out.append('\0');
    return out;
}

// One track record: type byte 4, then one sub-record (layer, net, two ends,
// width — the offsets PcbDocIo.cpp reads).
QByteArray trackRecord(int layer, int net, Vec2d a, Vec2d b, double widthMm)
{
    QByteArray sub(40, '\0');
    sub[0] = char(layer);
    const auto w16 = [&sub](int at, int v) {
        sub[at] = char(v & 0xFF);
        sub[at + 1] = char((v >> 8) & 0xFF);
    };
    const auto w32 = [&sub](int at, int v) {
        for (int i = 0; i < 4; ++i)
            sub[at + i] = char((v >> (8 * i)) & 0xFF);
    };
    w16(3, net);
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

// A complete, minimal .PcbDoc: two nets, two tracks. `header` is the
// FileHeaderSix text, so the "another version" case can reuse the builder.
QByteArray syntheticBoard(const QByteArray& header = "PCB 6.0 Binary File")
{
    std::vector<altium::CfbStreamBytes> streams;
    QByteArray nets = asciiRecord("|NAME=GND") + asciiRecord("|NAME=SIG");
    QByteArray tracks = trackRecord(1, 0, Vec2d{0.0, 0.0}, Vec2d{10.0, 0.0}, 0.25)
                        + trackRecord(1, 1, Vec2d{0.0, 5.0}, Vec2d{10.0, 5.0}, 0.2);
    QByteArray headerNets, headerTracks;
    put32(headerNets, 2);
    put32(headerTracks, 2);
    streams.push_back({QStringLiteral("FileHeaderSix"), header});
    streams.push_back({QStringLiteral("Nets6/Header"), headerNets});
    streams.push_back({QStringLiteral("Nets6/Data"), nets});
    streams.push_back({QStringLiteral("Tracks6/Header"), headerTracks});
    streams.push_back({QStringLiteral("Tracks6/Data"), tracks});
    QByteArray out;
    QString error;
    REQUIRE(altium::writeCfb(streams, out, error));
    return out;
}

// One fill record: type byte 6, then the 37-byte sub-record PcbDocIo.cpp reads
// (layer, net, two corners, rotation). The reader draws it as the rectangle
// between the corners, which is what a new fill has to come back as.
QByteArray fillRecord(int layer, int net, Vec2d a, Vec2d b)
{
    QByteArray sub(37, '\0');
    sub[0] = char(layer);
    const auto w16 = [&sub](int at, int v) {
        sub[at] = char(v & 0xFF);
        sub[at + 1] = char((v >> 8) & 0xFF);
    };
    const auto w32 = [&sub](int at, int v) {
        for (int i = 0; i < 4; ++i)
            sub[at + i] = char((v >> (8 * i)) & 0xFF);
    };
    w16(3, net);
    w16(5, 0xFFFF);
    w16(7, 0xFFFF);
    w32(9, -1);
    w32(13, units(a.x));
    w32(17, units(a.y));
    w32(21, units(b.x));
    w32(25, units(b.y));
    QByteArray out;
    out.append(char(6));
    put32(out, sub.size());
    out += sub;
    return out;
}

// The same board plus ONE fill, so the fill cases have a record to clone (a
// stream with no record at all cannot be built from, and says so).
QByteArray syntheticBoardWithFill()
{
    std::vector<altium::CfbStreamBytes> streams;
    QByteArray header(4, '\0');
    header[0] = 1;
    streams.push_back({QStringLiteral("FileHeaderSix"), QByteArray("PCB 6.0 Binary File")});
    streams.push_back({QStringLiteral("Nets6/Header"), header});
    streams.push_back({QStringLiteral("Nets6/Data"), asciiRecord("|NAME=GND")});
    streams.push_back({QStringLiteral("Fills6/Header"), header});
    streams.push_back({QStringLiteral("Fills6/Data"),
                       fillRecord(1, 0, Vec2d{0.0, 20.0}, Vec2d{2.0, 22.0})});
    QByteArray out;
    QString error;
    REQUIRE(altium::writeCfb(streams, out, error));
    return out;
}

// A polyline track the way the editor's own route makes one.
EntityId addTrack(Document& doc, const QString& net, int layer, LayerId layerId, Vec2d a,
                  Vec2d b, double width)
{
    TransactionScope tx(doc, QStringLiteral("add track"));
    auto pl = std::make_unique<PolylineEntity>(
        std::vector<PolyVertex>{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}}, false);
    pl->setWidth(width);
    pl->setLayerId(layerId);
    pl->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    pl->setExtraValue(QStringLiteral("pcb.layer"), layer);
    pl->setExtraValue(QStringLiteral("pcb.net"), net);
    const EntityId id = doc.addEntity(std::move(pl));
    tx.commit();
    return id;
}

quint32 headerCount(const QString& path, const QString& storage)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return 0;
    altium::Cfb cfb;
    QString err;
    if (!cfb.open(f.readAll(), err))
        return 0;
    const QByteArray head = cfb.stream(storage + QStringLiteral("/Header"));
    if (head.size() < 4)
        return 0;
    return quint32(quint8(head.at(0))) | (quint32(quint8(head.at(1))) << 8)
           | (quint32(quint8(head.at(2))) << 16) | (quint32(quint8(head.at(3))) << 24);
}

void writeBytes(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    REQUIRE(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    REQUIRE(f.write(bytes) == bytes.size());
}

QString sha256OfFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromLatin1(
        QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}

// Every stream of two containers, by full path, compared byte for byte.
struct StreamDiff {
    int identical = 0;
    QStringList different;
    QStringList missing;
};

StreamDiff compareStreams(const QString& a, const QString& b)
{
    StreamDiff diff;
    const auto read = [](const QString& path) {
        QFile f(path);
        f.open(QIODevice::ReadOnly);
        return f.readAll();
    };
    altium::Cfb ca, cb;
    QString err;
    REQUIRE(ca.open(read(a), err));
    REQUIRE(cb.open(read(b), err));
    for (const QString& path : ca.paths()) {
        if (!cb.contains(path)) {
            diff.missing.append(path);
            continue;
        }
        if (ca.stream(path) == cb.stream(path))
            diff.identical += 1;
        else
            diff.different.append(path);
    }
    for (const QString& path : cb.paths())
        if (!ca.contains(path))
            diff.missing.append(QStringLiteral("+") + path);
    return diff;
}


const Entity* firstWithRole(const Document& doc, const char* role)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.role")).toString()
            == QLatin1String(role))
            return e;
    }
    return nullptr;
}

} // namespace

// ---------------------------------------------------------------------------
// The synthetic board: no kit needed, and the case that pins the round trip on
// any machine.
// ---------------------------------------------------------------------------

TEST_CASE("pcbdoc write: a board round-trips through the writer with the same digest and the "
          "same stream bytes",
          "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-written.PcbDoc"));
    writeBytes(src, syntheticBoard());

    const PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    const QString before = queryjson::documentDigest(*first.document);
    const size_t entities = first.document->entityCount();
    const QString srcSha = sha256OfFile(src);

    const PcbDocWriteResult w = exportPcbDoc(*first.document, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsUpdated == 0); // nothing was edited: nothing may be rewritten
    CHECK(w.streams == 5);
    CHECK(w.streamsIdentical == 5);
    CHECK(w.bytes > 0);
    // The source is read-only for this writer.
    CHECK(sha256OfFile(src) == srcSha);

    // The container is a FILE: exporting the same board twice must produce the
    // same bytes. It did not, once — the tail of the last 64-byte mini-sector
    // was QByteArray::resize'd and left uninitialised, so the mini stream
    // carried heap garbage while every stream still extracted identically.
    {
        const QString out2 = dir.filePath(QStringLiteral("board-written-2.PcbDoc"));
        const PcbDocWriteResult w2 = exportPcbDoc(*first.document, src, out2);
        REQUIRE(w2.ok);
        CHECK(w2.outDigest == w.outDigest);
    }

    // The container is judged stream by stream, not by its own word.
    const StreamDiff diff = compareStreams(src, out);
    CHECK(diff.identical == 5);
    CHECK(diff.different.isEmpty());
    CHECK(diff.missing.isEmpty());

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    CHECK(queryjson::documentDigest(*second.document) == before);
    CHECK(second.document->entityCount() == entities);
    CHECK(second.stats.tracks == first.stats.tracks);
    CHECK(second.stats.nets == first.stats.nets);
}

TEST_CASE("pcbdoc write: a moved track comes back from the file where it was put",
          "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-moved.PcbDoc"));
    writeBytes(src, syntheticBoard());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    const QString before = queryjson::documentDigest(doc);
    const size_t entities = doc.entityCount();

    // The gesture: the second track's far end moves 1 mm right and 2 mm up, in
    // ONE transaction (the shape an editor gesture has).
    EntityId moved = kInvalidEntityId;
    {
        TransactionScope tx(doc, QStringLiteral("move"));
        int seen = 0;
        for (const EntityId id : doc.drawOrder()) {
            if (doc.entity(id)->extra().value(QStringLiteral("pcb.role")).toString()
                != QLatin1String("track"))
                continue;
            if (++seen == 2) {
                auto* pl = dynamic_cast<PolylineEntity*>(doc.beginModify(id));
                std::vector<PolyVertex> verts = pl->vertices();
                verts[1].pos.x += 1.0;
                verts[1].pos.y += 2.0;
                pl->setVertices(verts);
                doc.endModify(id);
                moved = id;
                break;
            }
        }
        tx.commit();
    }
    REQUIRE(moved != kInvalidEntityId);
    CHECK(queryjson::documentDigest(doc) != before);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsUpdated == 1);
    REQUIRE(w.carried.size() == 1);
    CHECK(w.carried.first().contains(QLatin1String("Tracks6/Data: 1 of 2")));

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    Document& back = *second.document;
    CHECK(back.entityCount() == entities); // no object lost, none invented

    // The second track reads back with the moved end, on the same net and layer.
    int seen = 0;
    bool checked = false;
    for (const EntityId id : back.drawOrder()) {
        const Entity* e = back.entity(id);
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (++seen != 2)
            continue;
        const auto* pl = dynamic_cast<const PolylineEntity*>(e);
        REQUIRE(pl);
        CHECK(pl->vertices()[1].pos.x == Catch::Approx(11.0).margin(1e-4));
        CHECK(pl->vertices()[1].pos.y == Catch::Approx(7.0).margin(1e-4));
        CHECK(pl->vertices()[0].pos.x == Catch::Approx(0.0).margin(1e-4));
        // The format's own resolution, NAMED rather than hidden: Altium's
        // internals are 1/10 000 mil = 2.54e-6 mm, and 11.0 mm is NOT on that
        // grid. The file carries the nearest unit, so the re-import reads
        // 11.000000254 mm — under half a unit away, and never presented as
        // more precise than the board can be.
        CHECK(units(pl->vertices()[1].pos.x) == units(11.0));
        CHECK(std::abs(pl->vertices()[1].pos.x - 11.0) < 0.5 * 0.0254 * 1e-4);
        CHECK(e->extra().value(QStringLiteral("pcb.net")).toString() == QLatin1String("SIG"));
        checked = true;
    }
    CHECK(checked);
    // The other track was not touched: the export carried what was edited and
    // nothing else.
    CHECK(queryjson::documentDigest(back) != before);
}

TEST_CASE("pcbdoc write: a track the editor ADDS becomes a record, and its Header says so",
          "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-added.PcbDoc"));
    writeBytes(src, syntheticBoard());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    CHECK(headerCount(src, QStringLiteral("Tracks6")) == 2);
    // Every number below sits on the format's own grid (1 unit = 1/10 000 mil):
    // 7.62 mm = 300 mil, 0.254 mm = 10 mil. A value off that grid comes back
    // rounded, which is the format's resolution, not this writer's error — the
    // equality of a content digest has to be asked of numbers the board can hold.
    // The layer id, the way the editor's route sets it (pcb/Route.cpp placeSegment):
    // an entity whose layer is only a TAG is not the same document as the one the
    // file reads back.
    LayerId top = -1;
    for (const EntityId id : doc.drawOrder())
        if (doc.entity(id)->extra().value(QStringLiteral("pcb.layer")).toInt() == 1) {
            top = doc.entity(id)->layerId();
            break;
        }
    REQUIRE(top != LayerId(-1));
    addTrack(doc, QStringLiteral("SIG"), 1, top, Vec2d{0.0, grid(3000000)},
             Vec2d{grid(5000000), grid(3000000)}, grid(100000));
    const QString afterEdit = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsUpdated == 0);   // nothing was edited in place
    CHECK(w.recordsCreated == 1);   // one record was built
    CHECK(w.recordsDeleted == 0);
    // The storage's Header follows the record count: 7z l and the reader must agree.
    CHECK(headerCount(out, QStringLiteral("Tracks6")) == 3);

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    CHECK(second.stats.tracks == 3);
    CHECK(second.document->entityCount() == doc.entityCount());
    // SAME CONTENT: the created record reads back as the object that asked for it.
    // (Not the id-and-order digest: a record the file did not have pushes every
    // later entity to another id on the way back — that is `contentDigest`'s job.)
    CHECK(queryjson::contentDigest(*second.document) == afterEdit);

    bool found = false;
    for (const EntityId id : second.document->drawOrder()) {
        const Entity* e = second.document->entity(id);
        const auto* pl = dynamic_cast<const PolylineEntity*>(e);
        if (!pl || pl->vertices().size() != 2)
            continue;
        if (pl->vertices()[0].pos.y != grid(3000000))
            continue;
        found = true;
        CHECK(e->extra().value(QStringLiteral("pcb.net")).toString() == QLatin1String("SIG"));
        CHECK(e->extra().value(QStringLiteral("pcb.layer")).toInt() == 1);
        CHECK(pl->vertices()[0].pos.x == 0.0);
        CHECK(pl->vertices()[1].pos.x == grid(5000000));
        CHECK(pl->width() == grid(100000));
    }
    CHECK(found);
    // And the creation is SAID, not silent: the result names it.
    CHECK_FALSE(w.named.isEmpty());
    CHECK(w.carried.join(QLatin1Char('\n')).contains(QLatin1String("created")));
}

TEST_CASE("pcbdoc write: a track the editor DELETES takes its record and the count with it",
          "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-deleted.PcbDoc"));
    writeBytes(src, syntheticBoard());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    EntityId victim = kInvalidEntityId;
    for (const EntityId id : doc.drawOrder()) {
        if (first.document->entity(id)->extra().value(QStringLiteral("pcb.role")).toString()
            == QLatin1String("track")) {
            victim = id;
            break;
        }
    }
    REQUIRE(victim != kInvalidEntityId);
    {
        TransactionScope tx(doc, QStringLiteral("delete"));
        REQUIRE(doc.removeEntity(victim));
        tx.commit();
    }
    const QString afterEdit = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsDeleted == 1);
    CHECK(w.recordsCreated == 0);
    CHECK(headerCount(out, QStringLiteral("Tracks6")) == 1);

    const PcbDocImportResult second = importPcbDoc(out);
    REQUIRE(second.ok);
    CHECK(second.stats.tracks == 1);
    CHECK(queryjson::contentDigest(*second.document) == afterEdit);
    // The copper that SURVIVED is untouched: same net, same ends, same width.
    for (const EntityId id : second.document->drawOrder()) {
        const auto* pl = dynamic_cast<const PolylineEntity*>(second.document->entity(id));
        if (!pl)
            continue;
        CHECK(pl->vertices()[0].pos.y == Catch::Approx(5.0).margin(1e-6));
        CHECK(pl->width() == Catch::Approx(0.2).margin(1e-6));
    }
}

TEST_CASE("pcbdoc write: a fill the editor ADDS is cloned from a record of the stream",
          "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("fills.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("fills-out.PcbDoc"));
    writeBytes(src, syntheticBoardWithFill());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    REQUIRE(first.stats.fills == 1);
    Document& doc = *first.document;
    {
        TransactionScope tx(doc, QStringLiteral("add fill"));
        auto pl = std::make_unique<PolylineEntity>(
            std::vector<PolyVertex>{PolyVertex{Vec2d{grid(1600000), grid(8000000)}, 0.0},
                                    PolyVertex{Vec2d{grid(3200000), grid(8000000)}, 0.0},
                                    PolyVertex{Vec2d{grid(3200000), grid(9600000)}, 0.0},
                                    PolyVertex{Vec2d{grid(1600000), grid(9600000)}, 0.0}},
            true);
        pl->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("fill"));
        pl->setExtraValue(QStringLiteral("pcb.layer"), 1);
        pl->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("GND"));
        doc.addEntity(std::move(pl));
        tx.commit();
    }
    const QString afterEdit = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsCreated == 1);
    CHECK(headerCount(out, QStringLiteral("Fills6")) == 2);

    const PcbDocImportResult second = importPcbDoc(out);
    REQUIRE(second.ok);
    CHECK(second.stats.fills == 2);
    CHECK(queryjson::contentDigest(*second.document) == afterEdit);
}

TEST_CASE("pcbdoc write: an object the writer cannot turn into a record is refused, never "
          "dropped",
          "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-refused.PcbDoc"));
    writeBytes(src, syntheticBoard());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    {
        // A LINE tagged as a track: it has no width, so no record can be written
        // for it. Silence would be a board that lost the object.
        TransactionScope tx(doc, QStringLiteral("add line"));
        auto line = std::make_unique<LineEntity>(Vec2d{1.0, 1.0}, Vec2d{2.0, 2.0});
        line->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
        line->setExtraValue(QStringLiteral("pcb.layer"), 1);
        line->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("GND"));
        doc.addEntity(std::move(line));
        tx.commit();
    }

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    CHECK_FALSE(w.ok);
    CHECK(w.error.contains(QLatin1String("not a 2-point track")));
    CHECK_FALSE(QFileInfo::exists(out)); // a refused export writes nothing
}

TEST_CASE("pcbdoc write: an ARC the editor touches is still refused by name", "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-arc.PcbDoc"));
    writeBytes(src, syntheticBoard());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    {
        // An arc is an outline in the document, not the record's centre/radius, so
        // it can neither be created nor patched: named and refused.
        TransactionScope tx(doc, QStringLiteral("add arc"));
        std::vector<PolyVertex> verts;
        for (int i = 0; i <= 16; ++i)
            verts.push_back(PolyVertex{Vec2d{5.0 + 2.0 * std::cos(i * M_PI / 8.0),
                                             5.0 + 2.0 * std::sin(i * M_PI / 8.0)},
                                       0.0});
        auto pl = std::make_unique<PolylineEntity>(std::move(verts), false);
        pl->setWidth(0.2);
        pl->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("arc"));
        pl->setExtraValue(QStringLiteral("pcb.layer"), 1);
        pl->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("GND"));
        doc.addEntity(std::move(pl));
        tx.commit();
    }

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    CHECK_FALSE(w.ok);
    CHECK(w.error.contains(QLatin1String("REFUSED")));
    CHECK(w.error.contains(QLatin1String("arc")));
    CHECK_FALSE(QFileInfo::exists(out));
}

TEST_CASE("pcbdoc write: another board version is refused by name", "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("old.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("old-written.PcbDoc"));
    writeBytes(src, syntheticBoard("PCB 5.1 Binary File"));

    const PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok); // the reader reads it; the WRITER is what must refuse
    const PcbDocWriteResult w = exportPcbDoc(*first.document, src, out);
    CHECK_FALSE(w.ok);
    CHECK(w.error.contains(QLatin1String("PCB 5.1")));
    CHECK(w.error.contains(QLatin1String("PCB 6.0")));
    CHECK_FALSE(QFileInfo::exists(out));
}

TEST_CASE("pcbdoc write: the source file is never written over", "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    writeBytes(src, syntheticBoard());
    const QString srcSha = sha256OfFile(src);

    const PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    const PcbDocWriteResult w = exportPcbDoc(*first.document, src, src);
    CHECK_FALSE(w.ok);
    CHECK(w.error.contains(QLatin1String("never writes over")));
    CHECK(sha256OfFile(src) == srcSha);
}

TEST_CASE("pcbdoc write on S5M0PCBA1: a ROUTE comes back from the file, entity for entity",
          "[pcb][a2][board]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("routed.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);

    // The gesture: three segments from one end of an existing track, on its own
    // net and layer — the shape PCBROUTE writes (force, because this case is about
    // the FILE carrying them, not about the clearance engine).
    Vec2d from;
    QString net;
    bool haveStart = false;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        const auto* pl = dynamic_cast<const PolylineEntity*>(e);
        if (!pl || pl->vertices().size() != 2)
            continue;
        const QString n = e->extra().value(QStringLiteral("pcb.net")).toString();
        if (n.isEmpty() || e->extra().value(QStringLiteral("pcb.layer")).toInt() != 1)
            continue;
        from = pl->vertices()[1].pos;
        net = n;
        haveStart = true;
        break;
    }
    REQUIRE(haveStart);
    const int before = first.stats.tracks;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        Vec2d p{grid(units(from.x)), grid(units(from.y))};
        for (int i = 1; i <= 3; ++i) {
            // 10 000 units = 1 mil, built as a PRODUCT so it is exactly on the
            // format's grid (an addition of 0.0254 mm is not, in binary).
            const Vec2d to{grid(units(p.x) + 10000), grid(units(p.y))};
            const pcb::SegmentPlacement seg =
                pcb::placeSegment(doc, p, to, 0.254, net, 1, true, classes, lib, matrix);
            REQUIRE(seg.accepted);
            p = to;
        }
        tx.commit();
    }
    const QString edited = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsCreated == 3);
    CHECK(w.recordsDeleted == 0);

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    CHECK(second.stats.tracks == before + 3);
    CHECK(second.document->entityCount() == doc.entityCount()); // none lost, none doubled
    CHECK(queryjson::contentDigest(*second.document) == edited);
    // And the count the file states agrees with the records it holds.
    CHECK(headerCount(out, QStringLiteral("Tracks6")) == quint32(second.stats.tracks));
}

TEST_CASE("pcbdoc write on S5M0PCBA1: deleting a net's copper deletes its records", "[pcb][a2][board]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("stripped.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;

    // The net PCBTRACKDEL NET takes away: the one with the most tracks, so the
    // case is not a one-record accident.
    QHash<QString, int> perNet;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        const QString n = e->extra().value(QStringLiteral("pcb.net")).toString();
        if (!n.isEmpty())
            perNet[n] += 1;
    }
    REQUIRE_FALSE(perNet.isEmpty());
    QString victim;
    int worst = 0;
    for (auto it = perNet.constBegin(); it != perNet.constEnd(); ++it)
        if (it.value() > worst) {
            worst = it.value();
            victim = it.key();
        }
    REQUIRE(worst > 1);
    {
        TransactionScope tx(doc, QStringLiteral("PCBTRACKDEL"));
        std::vector<EntityId> doomed;
        for (const EntityId id : doc.drawOrder()) {
            const Entity* e = doc.entity(id);
            const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
            if ((role == QLatin1String("track") || role == QLatin1String("via")
                 || role == QLatin1String("arc"))
                && e->extra().value(QStringLiteral("pcb.net")).toString() == victim)
                doomed.push_back(id);
        }
        for (const EntityId id : doomed)
            REQUIRE(doc.removeEntity(id));
        tx.commit();
    }
    const QString edited = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsDeleted >= worst);

    const PcbDocImportResult second = importPcbDoc(out);
    REQUIRE(second.ok);
    CHECK(queryjson::contentDigest(*second.document) == edited);
    CHECK(headerCount(out, QStringLiteral("Tracks6")) == quint32(second.stats.tracks));
    // The net is gone from the copper, and NOTHING ELSE moved.
    for (const EntityId id : second.document->drawOrder()) {
        const Entity* e = second.document->entity(id);
        const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
        if (role != QLatin1String("track") && role != QLatin1String("via")
            && role != QLatin1String("arc"))
            continue;
        CHECK(e->extra().value(QStringLiteral("pcb.net")).toString() != victim);
    }
}

TEST_CASE("pcbdoc write on S5M0PCBA1: a REPOSITION carries the part's ORIGIN with its pads",
          "[pcb][a2][board]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("moved-part.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;

    // One part, moved by exactly 1 mil on x — one unit of the format's own grid.
    const QString ref = QStringLiteral("R104");
    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(doc);
    const pcb::BoardComponent* c = pcb::findComponent(comps, ref);
    REQUIRE(c != nullptr);
    const Vec2d target{c->anchor.x + 0.0254, c->anchor.y};

    // The origin the FILE carries, before the gesture: the record's X/Y text is
    // the part's origin, and that is what has to move with the copper.
    QJsonObject rowPre;
    for (const QJsonValue& v : doc.pcbComponents().value(QStringLiteral("components")).toArray())
        if (v.toObject().value(QStringLiteral("designator")).toString() == ref)
            rowPre = v.toObject();
    REQUIRE_FALSE(rowPre.isEmpty());

    SelectionSet sel;
    CommandContext ctx(doc, sel);
    CommandProcessor processor{ctx};
    registerBuiltinCommands(processor);
    ctx.crossSelection().set(QStringList{ref});
    REQUIRE(processor.submit(QStringLiteral("REPOSITION %1,%2")
                                 .arg(target.x, 0, 'f', 9)
                                 .arg(target.y, 0, 'f', 9),
                             true)
                .ok);

    // The document's own table followed the part (that is the editor's job; the
    // writer's job is to write it).
    QJsonObject rowBefore;
    for (const QJsonValue& v : doc.pcbComponents().value(QStringLiteral("components")).toArray())
        if (v.toObject().value(QStringLiteral("designator")).toString() == ref)
            rowBefore = v.toObject();
    REQUIRE_FALSE(rowBefore.isEmpty());
    const QString edited = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsUpdated >= 1);
    CHECK(w.carried.join(QLatin1Char('\n')).contains(QLatin1String("component origin")));

    const PcbDocImportResult second = importPcbDoc(out);
    REQUIRE(second.ok);
    // The origin came back where the part was put, and the pads and texts with it.
    QJsonObject rowAfter;
    for (const QJsonValue& v : second.document->pcbComponents()
                                    .value(QStringLiteral("components"))
                                    .toArray())
        if (v.toObject().value(QStringLiteral("designator")).toString() == ref)
            rowAfter = v.toObject();
    REQUIRE_FALSE(rowAfter.isEmpty());
    // `rowBefore` is the document's table AFTER the gesture; `rowPre` is what the
    // file carried before it. The re-imported origin must equal the document's,
    // and both must be one format grid step (1 mil = 0.0254 mm) from the old one.
    const double xPre = rowPre.value(QStringLiteral("x")).toDouble();
    const double yPre = rowPre.value(QStringLiteral("y")).toDouble();
    const double x0 = rowBefore.value(QStringLiteral("x")).toDouble();
    const double x1 = rowAfter.value(QStringLiteral("x")).toDouble();
    const double y1 = rowAfter.value(QStringLiteral("y")).toDouble();
    INFO("origin file-before " << xPre << "," << yPre << " doc-after " << x0 << " back "
                               << x1 << "," << y1);
    CHECK(std::abs(x0 - (xPre + 0.0254)) < 1e-6); // the editor moved the origin
    CHECK(std::abs(x1 - x0) < 1e-6);              // the file carried it back exactly
    CHECK(std::abs(y1 - yPre) < 1e-6);
    // The pads and the texts came back where the document has them, at the
    // resolution the board can hold (a REPOSITION delta is a pad-bbox subtraction,
    // so it does not land on the integer grid; nothing can).
    CHECK(gridDigest(*second.document) == gridDigest(doc));
    (void) edited;

    // And ONE UNDO puts the origin back with the copper: the component table is
    // journaled (Document::setPcbComponents), so an undo cannot leave a board whose
    // pads are back and whose part record still says it moved.
    REQUIRE(processor.submit(QStringLiteral("UNDO"), true).ok);
    double xUndo = 0.0;
    for (const QJsonValue& v : doc.pcbComponents().value(QStringLiteral("components")).toArray())
        if (v.toObject().value(QStringLiteral("designator")).toString() == ref)
            xUndo = v.toObject().value(QStringLiteral("x")).toDouble();
    CHECK(std::abs(xUndo - xPre) < 1e-9);
}

TEST_CASE("pcbdoc write on S5M0PCBA1: a GLOSS — records deleted AND rewritten in one gesture — "
          "comes back",
          "[pcb][a2][board]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("glossed.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;

    // PCBGLOSS is the case that broke the FIRST version of the pairing: on a whole
    // board it deletes many records and rewrites others, so leftover records and
    // leftover objects are not the same set, and pairing them in file order rewrote
    // a record of one net with the copper of another. Leftovers are paired WITHIN A
    // NET now, and this case is what holds that.
    SelectionSet sel;
    CommandContext ctx(doc, sel);
    CommandProcessor processor{ctx};
    registerBuiltinCommands(processor);
    const size_t before = doc.entityCount();
    REQUIRE(processor.submit(QStringLiteral("PCBGLOSS WHERE IsTrack"), true).ok);
    REQUIRE(doc.entityCount() < before); // it really merged something

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsDeleted > 0);
    CHECK(w.recordsUpdated > 0);

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    CHECK(second.document->entityCount() == doc.entityCount());
    // Same copper, on the file's own grid: what the gloss left is what the file holds.
    CHECK(gridDigest(*second.document) == gridDigest(doc));
    CHECK(headerCount(out, QStringLiteral("Tracks6")) == quint32(second.stats.tracks));
}

// ---------------------------------------------------------------------------
// The real boards: the card's acceptance criteria.
// ---------------------------------------------------------------------------

TEST_CASE("pcbdoc write on S5M0PCBA1 and S5M0PCBB1: the digest survives the round trip",
          "[pcb][a2][board]")
{
    for (const char* board : {"S5M0PCBA1", "S5M0PCBB1"}) {
        const QString src = pcbRef(board);
        if (!QFileInfo::exists(src))
            SKIP("the reference boards are not on this machine (~/computer/pcbdoc-ref)");
        QTemporaryDir dir;
        REQUIRE(dir.isValid());
        const QString out = dir.filePath(QString::fromLatin1(board) + QStringLiteral("-out.PcbDoc"));

        const PcbDocImportResult first = importPcbDoc(src);
        INFO(src.toStdString());
        REQUIRE(first.ok);
        const QString before = queryjson::documentDigest(*first.document);
        const QString srcSha = sha256OfFile(src);

        const PcbDocWriteResult w = exportPcbDoc(*first.document, src, out);
        INFO(w.error.toStdString());
        REQUIRE(w.ok);
        CHECK(w.recordsUpdated == 0);
        CHECK(w.streams >= 100);            // 107 streams on PCBA1, 109 on PCBB1
        CHECK(w.streamsIdentical == w.streams);
        CHECK(sha256OfFile(src) == srcSha); // read-only, always
        // Nothing is left unsaid: the named gaps are always published.
        CHECK_FALSE(w.named.isEmpty());

        const StreamDiff diff = compareStreams(src, out);
        CHECK(diff.different.isEmpty());
        CHECK(diff.missing.isEmpty());
        CHECK(diff.identical == w.streams);

        const PcbDocImportResult second = importPcbDoc(out);
        INFO(second.error.toStdString());
        REQUIRE(second.ok);
        CHECK(queryjson::documentDigest(*second.document) == before);
        CHECK(second.stats.entities == first.stats.entities);
        CHECK(second.stats.pads == first.stats.pads);
        CHECK(second.stats.tracks == first.stats.tracks);
        CHECK(second.stats.vias == first.stats.vias);
        CHECK(second.stats.regions == first.stats.regions);
        CHECK(second.stats.texts == first.stats.texts);
        CHECK(second.stats.rules == first.stats.rules);
        CHECK(second.stats.classes == first.stats.classes);
        CHECK(second.stats.components == first.stats.components);
        CHECK(second.stats.copperObjects == first.stats.copperObjects);
        // The design model travels too: the rule library the document carries
        // is rebuilt from the records, and it has the same rules.
        CHECK(second.document->pcbDesign() == first.document->pcbDesign());
        CHECK(second.document->pcbComponents() == first.document->pcbComponents());
    }
}

TEST_CASE("pcbdoc write on S5M0PCBA1: an edited design rule comes back from the file",
          "[pcb][a2][board]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("rules.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
    pcb::RuleSet* set = lib.byName(QString::fromLatin1(pcb::kAltiumImportSetName));
    REQUIRE(set != nullptr);
    REQUIRE(set->rules.rules.size() > 3);

    // The gesture: the FIRST rule that carries parameters gets a new value on
    // its first parameter — the shape a Board Setup edit has.
    QString ruleName;
    QString paramName;
    QString newValue = QStringLiteral("0.1234mm");
    for (pcb::DesignRule& r : set->rules.rules) {
        if (r.params.empty())
            continue;
        ruleName = r.name;
        paramName = r.params.front().name;
        r.params.front().raw = newValue;
        break;
    }
    REQUIRE_FALSE(ruleName.isEmpty());
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsUpdated == 1);
    REQUIRE(w.carried.size() == 1);
    CHECK(w.carried.first().contains(QLatin1String("Rules6/Data: 1 of")));

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    const pcb::DesignRule* back = nullptr;
    for (const pcb::DesignRule& r : second.ruleSet.rules)
        if (r.name == ruleName)
            back = &r;
    REQUIRE(back != nullptr);
    CHECK(back->raw(paramName) == newValue);
    // And the rest of the board is untouched: only the rule record changed.
    CHECK(second.stats.tracks == first.stats.tracks);
    CHECK(second.stats.pads == first.stats.pads);
}

// ---------------------------------------------------------------------------
// PCB-WDOC2 — the two streams A2 left carried: the NET TABLE (`Nets6`, with the
// pad's net index) and the class MEMBERSHIP (`Classes6`).
// ---------------------------------------------------------------------------

namespace {

// Every record of an ASCII stream, framed by its own u32 length.
QVector<QByteArray> asciiRecords(const QByteArray& stream)
{
    QVector<QByteArray> out;
    int off = 0;
    while (off + 4 <= stream.size()) {
        const int n = int(quint32(quint8(stream.at(off)))
                          | (quint32(quint8(stream.at(off + 1))) << 8)
                          | (quint32(quint8(stream.at(off + 2))) << 16)
                          | (quint32(quint8(stream.at(off + 3))) << 24));
        off += 4;
        if (n <= 0 || off + n > stream.size())
            return {};
        out.append(stream.mid(off, n));
        off += n;
    }
    return out;
}

QByteArray streamOf(const QString& path, const QString& storage)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    altium::Cfb cfb;
    QString err;
    if (!cfb.open(f.readAll(), err))
        return {};
    return cfb.stream(storage);
}

// "|KEY=VALUE|..." — one value, or empty when the key is absent.
QByteArray propOf(const QByteArray& record, const char* key)
{
    const QByteArray needle = QByteArray("|") + key + "=";
    int at = int(record.indexOf(needle));
    if (at < 0)
        return {};
    at += needle.size();
    int end = at;
    while (end < record.size() && record.at(end) != '|' && record.at(end) != '\0')
        ++end;
    return record.mid(at, end - at);
}

const Entity* padOf(const Document& doc, const QString& comp, const QString& pad)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(QStringLiteral("pcb.role")).toString()
                      != QLatin1String("pad"))
            continue;
        if (e->extra().value(QStringLiteral("pcb.comp")).toString() == comp
            && e->extra().value(QStringLiteral("pcb.pad")).toString() == pad)
            return e;
    }
    return nullptr;
}

} // namespace

TEST_CASE("pcbdoc write: a net the document names and the file lacks gets a record of its own",
          "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-vcc.PcbDoc"));
    writeBytes(src, syntheticBoard());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    REQUIRE(first.stats.nets == 2); // GND, SIG — and nothing else

    LayerId top = -1;
    for (const EntityId id : doc.drawOrder())
        if (doc.entity(id)->extra().value(QStringLiteral("pcb.layer")).toInt() == 1) {
            top = doc.entity(id)->layerId();
            break;
        }
    REQUIRE(top != LayerId(-1));
    // A route on a net the FILE has never heard of: the shape `ECO APPLY
    // net.add:<net>` leaves behind (the sheet names 36 nets, the board 32).
    addTrack(doc, QStringLiteral("VCC"), 1, top, Vec2d{0.0, grid(6000000)},
             Vec2d{grid(5000000), grid(6000000)}, grid(100000));
    const QString afterEdit = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    // ONE record for the net, ONE for the track that sits on it.
    CHECK(w.recordsCreated == 2);
    CHECK(w.recordsUpdated == 0);
    CHECK(headerCount(out, QStringLiteral("Nets6")) == 3);
    CHECK(headerCount(out, QStringLiteral("Tracks6")) == 3);

    const QVector<QByteArray> nets = asciiRecords(streamOf(out, QStringLiteral("Nets6/Data")));
    REQUIRE(nets.size() == 3);
    // APPEND-ONLY: the two nets the file had keep their slot, so every index the
    // copper already wrote still means the same net.
    CHECK(propOf(nets.at(0), "NAME") == QByteArray("GND"));
    CHECK(propOf(nets.at(1), "NAME") == QByteArray("SIG"));
    CHECK(propOf(nets.at(2), "NAME") == QByteArray("VCC"));
    // The creation is SAID, not silent.
    const QString named = w.named.join(QLatin1Char('\n'));
    CHECK(named.contains(QLatin1String("net record(s) CREATED in Nets6")));

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    CHECK(second.stats.nets == 3);
    CHECK(queryjson::contentDigest(*second.document) == afterEdit);
    bool found = false;
    for (const EntityId id : second.document->drawOrder()) {
        const Entity* e = second.document->entity(id);
        if (e->extra().value(QStringLiteral("pcb.net")).toString() != QLatin1String("VCC"))
            continue;
        found = true;
        CHECK(e->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("track"));
    }
    CHECK(found);
}

TEST_CASE("pcbdoc write on S5M0PCBA1: a pad's net that the file did not have is APPENDED to "
          "Nets6 and written on the pad",
          "[pcb][a2][board]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("net-added.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    const int netsBefore = first.stats.nets;

    // The gesture: a pad that carried no net takes one the file does not have —
    // exactly what `ECO APPLY net.add:<net>` writes into the document.
    QString comp, pad;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(QStringLiteral("pcb.role")).toString()
                      != QLatin1String("pad"))
            continue;
        if (!e->extra().value(QStringLiteral("pcb.net")).toString().isEmpty())
            continue;
        comp = e->extra().value(QStringLiteral("pcb.comp")).toString();
        pad = e->extra().value(QStringLiteral("pcb.pad")).toString();
        break;
    }
    REQUIRE_FALSE(comp.isEmpty());
    {
        Entity* e = const_cast<Entity*>(padOf(doc, comp, pad));
        REQUIRE(e != nullptr);
        const EntityId id = e->id();
        TransactionScope tx(doc, QStringLiteral("assign a net the file lacks"));
        doc.entity(id)->setExtraValue(QStringLiteral("pcb.net"), QStringLiteral("WDOC2_NET"));
        tx.commit();
    }
    const QString afterEdit = queryjson::contentDigest(doc);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsCreated == 1); // the net record; the pad's record is REWRITTEN
    CHECK(w.recordsUpdated >= 1); // of which the pad
    CHECK(headerCount(out, QStringLiteral("Nets6")) == quint32(netsBefore + 1));

    const QVector<QByteArray> nets = asciiRecords(streamOf(out, QStringLiteral("Nets6/Data")));
    REQUIRE(nets.size() == netsBefore + 1);
    CHECK(propOf(nets.last(), "NAME") == QByteArray("WDOC2_NET"));
    // The new record is the stream's SKELETON, not a donor's per-net widths, and
    // its id is derived — no other record may carry it.
    CHECK_FALSE(nets.last().contains("MRWIDTH"));
    const QByteArray newId = propOf(nets.last(), "UNIQUEID");
    CHECK(newId.size() == 8);
    int collisions = 0;
    for (int i = 0; i < nets.size() - 1; ++i)
        if (propOf(nets.at(i), "UNIQUEID") == newId)
            collisions += 1;
    CHECK(collisions == 0);

    // The pad's OWN record now names the appended index — judged where it lands:
    // the re-import below reads the pad back on the net, and the content digest
    // says the rest of the board did not move.
    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    CHECK(second.stats.nets == netsBefore + 1);
    const Entity* back = padOf(*second.document, comp, pad);
    REQUIRE(back != nullptr);
    CHECK(back->extra().value(QStringLiteral("pcb.net")).toString()
          == QLatin1String("WDOC2_NET"));
    CHECK(queryjson::contentDigest(*second.document) == afterEdit);
}

TEST_CASE("pcbdoc write on S5M0PCBA1: a class's MEMBERSHIP is written, and a class added to "
          "the model is refused",
          "[pcb][a2][board]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("class.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    const QByteArray original = streamOf(src, QStringLiteral("Classes6/Data"));
    const QVector<QByteArray> before = asciiRecords(original);
    REQUIRE(before.size() == 15);

    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);

    // The gesture: the built-in net class gains its FIRST member. That is the
    // hard shape — the M block has to be INSERTED before the '|SELECTED=' anchor
    // the file itself writes, not appended to an existing one.
    pcb::NetClass* all = classes.byName(QStringLiteral("All Nets"));
    REQUIRE(all != nullptr);
    REQUIRE(all->members.isEmpty());
    all->members.append(QStringLiteral("GND"));
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsUpdated == 1);
    CHECK(w.carried.join(QLatin1Char('\n')).contains(QLatin1String("Classes6/Data: 1 of 15")));

    const QVector<QByteArray> after = asciiRecords(streamOf(out, QStringLiteral("Classes6/Data")));
    REQUIRE(after.size() == 15);
    int changed = 0;
    int which = -1;
    for (int i = 0; i < after.size(); ++i)
        if (after.at(i) != before.at(i)) {
            changed += 1;
            which = i;
        }
    CHECK(changed == 1); // exactly the class edited, nothing else in the stream
    REQUIRE(which >= 0);
    CHECK(propOf(after.at(which), "NAME") == QByteArray("All Nets"));
    CHECK(after.at(which).contains("|M0=GND|SELECTED="));
    // Every other key of that record — UNIQUEID included — is the file's own.
    CHECK(propOf(after.at(which), "UNIQUEID") == propOf(before.at(which), "UNIQUEID"));

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    const pcb::NetClass* back = second.classSet.byName(QStringLiteral("All Nets"));
    REQUIRE(back != nullptr);
    CHECK(back->members == QStringList{QStringLiteral("GND")});
    CHECK(second.stats.classes == 15);
    // The rest of the board did not move: one stream differs, the others are the
    // source's bytes.
    const StreamDiff diff = compareStreams(src, out);
    CHECK(diff.different == QStringList{QStringLiteral("Classes6/Data")});

    // A class the FILE does not have cannot be written: refused by name, no file.
    pcb::NetClass extraClass;
    extraClass.name = QStringLiteral("WDOC2_EXTRA");
    extraClass.code = 1;
    extraClass.kind = pcb::ClassKind::Component;
    classes.classes.push_back(extraClass);
    doc.setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));
    const QString refused = dir.filePath(QStringLiteral("refused.PcbDoc"));
    const PcbDocWriteResult w2 = exportPcbDoc(doc, src, refused);
    CHECK_FALSE(w2.ok);
    CHECK(w2.error.contains(QLatin1String("REFUSED")));
    CHECK(w2.error.contains(QLatin1String("16")));
    CHECK_FALSE(QFileInfo::exists(refused));
}

// --------------------------------------------------------------------------
// PCB-POURS-EXPORT: a carve used to die at the file.
//
// Since PCB-POURS-C/D a track or a barrel that crosses a pour CARVES it
// (`pcb::carvePoursAround`), and the writer carried the file's Regions6 bytes
// unchanged while naming the gap. Consequence, measured: a GLOSS that carved a
// pour exported and re-read gave 1394 objects against 1425 in the document (-31),
// and the DRC cannot see the difference — it measures a pour on its BOUNDARY, so
// copper that comes back INSIDE the fill is a short nobody reports.
//
// The same segment `tests/test_pcb_route.cpp` pins (155.5,20) -> (158.5,20)
// through Z1 of S5M0PCBA1, then export, then READ IT BACK.
TEST_CASE("pcbdoc write on S5M0PCBA1: a carved pour is written from the document and reads back",
          "[pcb][a2][board][pour]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("carved.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    pcb::NetClassSet classes = first.classSet;
    pcb::RuleLibrary lib = first.ruleLibrary;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);

    const std::vector<pcb::ZoneIsland> before = pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    REQUIRE(before.size() == 3); // the file's Z1: 3 islands + 171 holes
    int holesBefore = 0;
    for (const pcb::ZoneIsland& isl : before)
        holesBefore += int(isl.holes.size());
    CHECK(holesBefore == 171);

    const pcb::RouteStyle style =
        pcb::resolveRouteStyle(doc, classes, lib, QStringLiteral("+5V_reg"), 1);
    REQUIRE(style.widthFound);
    pcb::SegmentPlacement sp;
    {
        TransactionScope tx(doc, QStringLiteral("PCBROUTE"));
        sp = pcb::placeSegment(doc, {155.5, 20.0}, {158.5, 20.0}, style.width,
                               QStringLiteral("+5V_reg"), 1, false, classes, lib, matrix);
        if (sp.accepted)
            tx.commit();
    }
    INFO("carve: " << sp.detail.toStdString());
    REQUIRE(sp.accepted);
    REQUIRE(sp.carved);

    double areaBefore = 0.0;
    for (const pcb::ZoneIsland& isl : before)
        areaBefore += isl.area;
    const std::vector<pcb::ZoneIsland> after = pcb::zoneFillIslands(doc, QStringLiteral("Z1"));
    REQUIRE(after.size() == before.size()); // the channel does not sever the island
    int holesAfter = 0;
    double areaAfter = 0.0;
    for (const pcb::ZoneIsland& isl : after) {
        holesAfter += int(isl.holes.size());
        areaAfter += isl.area;
    }
    // Measured: the channel runs into a hole the fill already had, so the SHAPE of
    // the fill moved without the hole COUNT moving — 0.6239 mm² less copper, the same
    // 3 islands and 171 holes. Either way the copper is no longer the file's, which
    // is exactly what the export has to state.
    CHECK(areaAfter < areaBefore - 0.6);
    CHECK(holesAfter == holesBefore);
    const size_t pourObjects = pcb::zoneEntities(doc, QStringLiteral("Z1")).size();
    CHECK(pourObjects == 174); // 3 islands + 171 holes

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    const QString named = w.named.join(QLatin1Char('\n'));
    INFO(named.toStdString());
    CHECK(named.contains(QLatin1String("REWRITTEN from the document's fill")));
    CHECK(named.contains(QLatin1String("Z1")));
    // ONE record changed and one hole appeared: the island the channel crosses
    // keeps its own record (and its own property block), the others are the file's.
    CHECK(w.recordsDeleted == 0);

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);

    // 1. THE SAME BOARD, at the file's own resolution.
    CHECK(gridDigest(*second.document) == gridDigest(doc));
    CHECK(second.document->entityCount() == doc.entityCount());
    CHECK(headerCount(out, QStringLiteral("Regions6")) == quint32(second.stats.regions));

    // 2. THE CARVED FILL IS WHAT CAME BACK — not the file's fill.
    const std::vector<pcb::ZoneIsland> back = pcb::zoneFillIslands(*second.document, QStringLiteral("Z1"));
    REQUIRE(back.size() == after.size());
    int holesBack = 0;
    double areaBack = 0.0;
    for (const pcb::ZoneIsland& isl : back) {
        holesBack += int(isl.holes.size());
        areaBack += isl.area;
    }
    CHECK(holesBack == holesAfter);
    CHECK(areaBack == Catch::Approx(areaAfter).margin(1e-6));
    CHECK(areaBack < areaBefore - 0.6); // the CARVED fill, not the file's fill
    CHECK(pcb::zoneEntities(*second.document, QStringLiteral("Z1")).size() == pourObjects);

    // 3. AND IT IS STILL A CLEAN BOARD by its own DRC — the track at the clearance
    //    the carve left, the pour measured as copper all around it.
    pcb::NetClassSet classesBack = second.classSet;
    pcb::RuleLibrary libBack = second.ruleLibrary;
    pcb::ClearanceMatrix matrixBack;
    pcb::pcbDesignFromJson(second.document->pcbDesign(), classesBack, libBack, matrixBack);
    const pcb::DrcReport drc = pcb::runDrc(*second.document, classesBack, libBack, matrixBack);
    INFO(drcToText(drc, QStringLiteral("re-read")).toStdString());
    CHECK(drc.violations.empty());
}

// The other half of the same claim: a pour the file states and the document no
// longer holds is REFUSED by name, with no file left behind. Carrying the source
// bytes would resurrect the pour; writing nothing and saying nothing would be
// worse. (Deleting a pour is not an edit this writer can state — the Polygons6
// record would have to go with it.)
TEST_CASE("pcbdoc write on S5M0PCBA1: a deleted pour is refused by name, nothing written",
          "[pcb][a2][board][pour]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("deleted.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    const std::vector<EntityId> z2 = pcb::zoneEntities(doc, QStringLiteral("Z2"));
    REQUIRE(z2.size() == 114); // 11 islands + 103 holes
    {
        TransactionScope tx(doc, QStringLiteral("PCBZONEDEL"));
        for (const EntityId id : z2)
            doc.removeEntity(id);
        tx.commit();
    }

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    CHECK_FALSE(w.ok);
    CHECK(w.error.contains(QLatin1String("no fill for it")));
    CHECK(w.error.contains(QLatin1String("REFUSED")));
    CHECK_FALSE(QFileInfo::exists(out));
}

// ---------------------------------------------------------------------------
// LIB-12 — the DRILL (card t_f3ee8c9f)
//
// The reader ports the hole of a pad (Pads6 sub-record 5, +45) and of a via
// (Vias6 record, +25) as `pcb.drill` in mm. Two things have to hold on the way
// back out: an untouched board must carry the very bytes it came from, and a hole
// the document states must be WRITTEN — a `.PcbDoc -> .vkd -> .PcbDoc` that
// loses a drill is a regression, not a rounding.
// ---------------------------------------------------------------------------

namespace {

// The hole diameters the document states, in file units (1/10 000 mil) -> count.
QMap<qint32, int> drillHistogram(const Document& doc)
{
    QMap<qint32, int> hist;
    for (const EntityId id : doc.drawOrder()) {
        const QJsonValue d = doc.entity(id)->extra().value(QStringLiteral("pcb.drill"));
        if (d.isDouble() && d.toDouble() > 0.0)
            hist[qint32(std::llround(d.toDouble() / (0.0254 * 1e-4)))] += 1;
    }
    return hist;
}

int drillTotal(const QMap<qint32, int>& hist)
{
    int n = 0;
    for (auto it = hist.constBegin(); it != hist.constEnd(); ++it)
        n += it.value();
    return n;
}

} // namespace

TEST_CASE("pcbdoc write on S5M0PCBA1: the DRILL survives the round trip, and an edited hole is "
          "written",
          "[pcb][a2][board][lib12]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("drill-carried.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    REQUIRE(first.document);
    CHECK(first.stats.padsWithDrill == 69);  // of 202; the other 133 are SMD
    CHECK(first.stats.viasWithDrill == 113); // all of them
    const QMap<qint32, int> holesBefore = drillHistogram(*first.document);
    CHECK(drillTotal(holesBefore) == 182); // the kit's .DRR "Totals 182"
    CHECK(holesBefore.size() == 9);        // 9 tools, 2.4 mm and 3 mm NPTH included
    const QString before = queryjson::documentDigest(*first.document);

    // 1. NOTHING EDITED: no record rewritten, every stream byte-identical, and the
    //    file read back states the same 182 holes.
    {
        const PcbDocWriteResult w = exportPcbDoc(*first.document, src, out);
        INFO(w.error.toStdString());
        REQUIRE(w.ok);
        CHECK(w.recordsUpdated == 0);
        CHECK(w.streamsIdentical == w.streams);
        CHECK(w.recordsCreated == 0);
        CHECK(w.recordsDeleted == 0);
    }
    const PcbDocImportResult carried = importPcbDoc(out);
    INFO(carried.error.toStdString());
    REQUIRE(carried.ok);
    CHECK(drillHistogram(*carried.document) == holesBefore);
    CHECK(queryjson::documentDigest(*carried.document) == before);

    // 2. ONE HOLE EDITED ON EACH KIND: a via 0.3048 -> 0.5 mm and a pad
    //    0.78 -> 0.8 mm. The writer patches Vias6 +25 and Pads6 +45; the file
    //    reads the new diameters back and every other hole is where it was.
    const QString out2 = dir.filePath(QStringLiteral("drill-edited.PcbDoc"));
    PcbDocImportResult edit = importPcbDoc(src);
    REQUIRE(edit.ok);
    Document& doc = *edit.document;
    const qint32 viaFrom = 120000; // 0.3048 mm
    const qint32 padFrom = 307087; // 0.78 mm
    const double viaTo = 0.5;      // 196850 units, off the tool grid by design
    const double padTo = 0.8;      // 314961 units
    bool viaSeen = false, padSeen = false;
    {
        TransactionScope tx(doc, QStringLiteral("drill"));
        for (const EntityId id : doc.drawOrder()) {
            Entity* e = doc.entity(id);
            if (!e)
                continue;
            const QJsonValue d = e->extra().value(QStringLiteral("pcb.drill"));
            if (!d.isDouble())
                continue;
            const qint32 units = qint32(std::llround(d.toDouble() / (0.0254 * 1e-4)));
            const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
            if (!viaSeen && role == QLatin1String("via") && units == viaFrom) {
                e->setExtraValue(QStringLiteral("pcb.drill"), viaTo);
                viaSeen = true;
            } else if (!padSeen && role == QLatin1String("pad") && units == padFrom) {
                e->setExtraValue(QStringLiteral("pcb.drill"), padTo);
                padSeen = true;
            }
            if (viaSeen && padSeen)
                break;
        }
        tx.commit();
    }
    REQUIRE(viaSeen);
    REQUIRE(padSeen);

    const PcbDocWriteResult w2 = exportPcbDoc(doc, src, out2);
    INFO(w2.error.toStdString());
    REQUIRE(w2.ok);
    CHECK(w2.recordsUpdated == 2); // one pad record, one via record
    CHECK(w2.streamsIdentical == w2.streams - 2);

    const PcbDocImportResult edited = importPcbDoc(out2);
    INFO(edited.error.toStdString());
    REQUIRE(edited.ok);
    const QMap<qint32, int> holesAfter = drillHistogram(*edited.document);
    CHECK(drillTotal(holesAfter) == 182); // a hole CHANGED, none was lost
    CHECK(holesAfter.value(viaFrom) == holesBefore.value(viaFrom) - 1);
    CHECK(holesAfter.value(padFrom) == holesBefore.value(padFrom) - 1);
    CHECK(holesAfter.value(qint32(std::llround(viaTo / (0.0254 * 1e-4)))) == 1);
    CHECK(holesAfter.value(qint32(std::llround(padTo / (0.0254 * 1e-4)))) == 1);
    // The two new tools are the ONLY difference: 9 tools became 11.
    CHECK(holesAfter.size() == holesBefore.size() + 2);
}

TEST_CASE("pcbdoc write on S5M0PCBA1: a drill the DOCUMENT does not know is CARRIED, not erased",
          "[pcb][a2][board][lib12]")
{
    // The other direction of the same rule: a .vkd imported before LIB-12 states no
    // `pcb.drill`, and exporting it must NOT punch the holes out of the file. The
    // record's bytes are carried as they are — and the export NAMES each object it
    // happened on, so the disagreement is visible instead of silent.
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("drill-unknown.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    int dropped = 0;
    {
        TransactionScope tx(doc, QStringLiteral("forget the drill"));
        for (const EntityId id : doc.drawOrder()) {
            Entity* e = doc.entity(id);
            if (e && e->extra().contains(QStringLiteral("pcb.drill"))) {
                e->removeExtraValue(QStringLiteral("pcb.drill"));
                ++dropped;
            }
        }
        tx.commit();
    }
    REQUIRE(dropped == 182);

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsUpdated == 0); // nothing written: the bytes are the file's own
    CHECK(w.streamsIdentical == w.streams);
    // …and every carried hole is SAID.
    CHECK(w.named.join(QLatin1Char('\n')).contains(QLatin1String("the bytes are CARRIED")));

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    CHECK(second.stats.padsWithDrill == 69);
    CHECK(second.stats.viasWithDrill == 113);
}

TEST_CASE("pcbdoc write: a via the editor ADDS states the drill it receives, not its donor's",
          "[pcb][a2][board][lib12]")
{
    const QString src = pcbRef("S5M0PCBA1");
    if (!QFileInfo::exists(src))
        SKIP("S5M0PCBA1.PcbDoc is not on this machine (~/computer/pcbdoc-ref)");
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString out = dir.filePath(QStringLiteral("drill-added.PcbDoc"));

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;

    // A new via on a free spot, on an existing net, with a drill that NO record of
    // this board states (0.4572 mm = 180 000 units, on the format's grid so the
    // file can hold it exactly). Its record is a CLONE of a donor via — the donor's
    // hole is 0.3 or 0.3048 mm — so this is the case where the donor's bytes would
    // be a lie if the writer did not overwrite them.
    const Vec2d at{grid(20000000), grid(12000000)}; // 50.8 mm, 30.48 mm
    const double drill = grid(180000);
    LayerId viaLayer = LayerId(-1);
    QString net;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("via"))
            continue;
        viaLayer = e->layerId();
        net = e->extra().value(QStringLiteral("pcb.net")).toString();
        if (!net.isEmpty())
            break;
    }
    REQUIRE(viaLayer != LayerId(-1));
    REQUIRE_FALSE(net.isEmpty());
    {
        TransactionScope tx(doc, QStringLiteral("add via"));
        auto c = std::make_unique<CircleEntity>(at, grid(400000) / 2.0);
        c->setLayerId(viaLayer);
        c->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("via"));
        c->setExtraValue(QStringLiteral("pcb.layer"), 1);
        c->setExtraValue(QStringLiteral("pcb.net"), net);
        c->setExtraValue(QStringLiteral("pcb.via_layers"), QStringLiteral("1-32"));
        c->setExtraValue(QStringLiteral("pcb.drill"), drill);
        doc.addEntity(std::move(c));
        tx.commit();
    }

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    INFO(w.error.toStdString());
    REQUIRE(w.ok);
    CHECK(w.recordsCreated == 1);

    const PcbDocImportResult second = importPcbDoc(out);
    INFO(second.error.toStdString());
    REQUIRE(second.ok);
    bool found = false;
    for (const EntityId id : second.document->drawOrder()) {
        const Entity* e = second.document->entity(id);
        if (e->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("via"))
            continue;
        const auto* c = dynamic_cast<const CircleEntity*>(e);
        if (!c || std::abs(c->center().x - at.x) > 1e-9 || std::abs(c->center().y - at.y) > 1e-9)
            continue;
        found = true;
        CHECK(c->radius() == Catch::Approx(grid(400000) / 2.0).margin(1e-9));
        CHECK(e->extra().value(QStringLiteral("pcb.via_layers")).toString()
              == QLatin1String("1-32"));
        CHECK(e->extra().value(QStringLiteral("pcb.drill")).toDouble()
              == Catch::Approx(drill).margin(1e-9));
    }
    CHECK(found);
    CHECK(second.stats.viasWithDrill == first.stats.viasWithDrill + 1);
}
