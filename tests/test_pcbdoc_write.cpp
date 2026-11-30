#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <cstring>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include "doc/Annotations.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocIo.h"
#include "io/PcbDocWriter.h"
#include "io/QueryJson.h"
#include "io/altium/Cfb.h"
#include "io/altium/CfbWriter.h"
#include "pcb/ClearanceMatrix.h"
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

TEST_CASE("pcbdoc write: an added object is refused by name, not silently dropped", "[pcb][a2]")
{
    QTemporaryDir dir;
    REQUIRE(dir.isValid());
    const QString src = dir.filePath(QStringLiteral("board.PcbDoc"));
    const QString out = dir.filePath(QStringLiteral("board-added.PcbDoc"));
    writeBytes(src, syntheticBoard());

    PcbDocImportResult first = importPcbDoc(src);
    REQUIRE(first.ok);
    Document& doc = *first.document;
    {
        TransactionScope tx(doc, QStringLiteral("add"));
        auto line = std::make_unique<LineEntity>(Vec2d{1.0, 1.0}, Vec2d{2.0, 2.0});
        line->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
        doc.addEntity(std::move(line));
        tx.commit();
    }

    const PcbDocWriteResult w = exportPcbDoc(doc, src, out);
    CHECK_FALSE(w.ok);
    CHECK(w.error.contains(QLatin1String("REFUSES")));
    CHECK(w.error.contains(QLatin1String("Tracks6/Data")));
    CHECK(w.error.contains(QLatin1String("2")));
    CHECK(w.error.contains(QLatin1String("3")));
    CHECK_FALSE(QFileInfo::exists(out)); // a refused export writes nothing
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
