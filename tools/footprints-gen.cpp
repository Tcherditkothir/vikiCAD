// footprintc — regenerates the footprint library shipped in share/footprints.
//
// The library is a folder of ordinary .vkd documents (one BlockDef each) plus an
// index.json — the exact twin of share/symbols and tools/symbols-gen.cpp. The
// difference is what the index adds: the TRIO LINK (symbol ↔ footprint ↔ 3D
// model, by canonical name), which no file in the repository stated before.
//
//     cmake --build build/debug -j12 --target footprintc
//     ./build/debug/tools/footprintc share/footprints        (default: share/footprints)
//
// A pad is the entity the .PcbDoc importer already writes (Pads6): a closed
// zero-width PolylineEntity (or a CircleEntity when the pad is round) carrying
// `pcb.role="pad"`, `pcb.pad`, `pcb.layer` — built here through
// pcb::padGeometry, the ONE function that knows what a pad outline is, so a
// footprint pad and a board pad cannot be two different shapes.
//
// THE INDEX IS WRITTEN BY RE-READING THE FILES JUST WRITTEN. It is not a copy
// of the specs in this file: after saving each library document, the tool loads
// it back through NativeStore, reads the block's own metadata
// (`BlockDef::meta`, key "footprint") and its pads, and builds the index from
// THAT. An index that disagrees with the documents is therefore impossible to
// produce — and `git diff` after a second run is empty.

#include <cmath>
#include <memory>
#include <vector>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "doc/Block.h"
#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "pcb/FootprintLib.h"
#include "pcb/PadStack.h"

using namespace viki;

namespace {

// Altium layer codes the library uses (pcb/LayerTable.h).
constexpr int kTopCopper = 1;
constexpr int kTopOverlay = 33;

struct PadSpec {
    const char* designator;
    double x = 0.0;
    double y = 0.0;
    double w = 0.0; // full extent along the pad's own x
    double h = 0.0;
    double rotationDeg = 0.0;
    pcb::PadShape shape = pcb::PadShape::Rect;
};

struct LineSpec {
    double x0, y0, x1, y1;
    double width;
    int layer;
};

struct FootprintSpec {
    const char* name;
    const char* description;
    const char* prefix;
    const char* symbol;  // trio: canonical symbol name in share/symbols
    const char* model3d; // trio: canonical 3D model name
    double heightMm;
    double courtyardW;
    double courtyardH;
    int referenceLayer;
    QStringList tags;
    std::vector<PadSpec> pads;
    std::vector<LineSpec> lines;
};

// Adds a pad through the shared outline builder, then tags it exactly as the
// .PcbDoc reader tags a pad.
void addPad(BlockDef* def, const PadSpec& p)
{
    const double rad = p.rotationDeg * M_PI / 180.0;
    const pcb::PadGeometry g = pcb::padGeometry(Vec2d{p.x, p.y}, pcb::PadSize{p.w, p.h}, rad,
                                                p.shape);
    std::unique_ptr<Entity> e;
    if (g.circle) {
        e = std::make_unique<CircleEntity>(g.centre, g.radius);
    } else {
        std::vector<PolyVertex> verts;
        verts.reserve(g.outline.size());
        for (const Vec2d& v : g.outline)
            verts.push_back(PolyVertex{v, 0.0});
        auto poly = std::make_unique<PolylineEntity>(std::move(verts), true);
        poly->setWidth(0.0);
        e = std::move(poly);
    }
    e->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("pad"));
    e->setExtraValue(QStringLiteral("pcb.layer"), kTopCopper);
    e->setExtraValue(QStringLiteral("pcb.pad"), QString::fromUtf8(p.designator));
    def->entities.push_back(std::move(e));
}

// Silkscreen is a plain PolylineEntity on the top overlay: the same entity the
// board carries, so a pour needs no conversion at all.
void addLine(BlockDef* def, const LineSpec& l)
{
    auto poly = std::make_unique<PolylineEntity>(
        std::vector<PolyVertex>{PolyVertex{Vec2d{l.x0, l.y0}, 0.0},
                                PolyVertex{Vec2d{l.x1, l.y1}, 0.0}},
        false);
    poly->setWidth(l.width);
    poly->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    poly->setExtraValue(QStringLiteral("pcb.layer"), l.layer);
    def->entities.push_back(std::move(poly));
}

// The block's tag bag. Everything the index repeats is stated HERE first: the
// document is the source of truth, the index is derived from it.
QJsonObject footprintMeta(const FootprintSpec& s)
{
    QJsonArray tags;
    for (const QString& t : s.tags)
        tags.append(t);
    QJsonObject meta;
    meta.insert(QStringLiteral("name"), QString::fromUtf8(s.name));
    meta.insert(QStringLiteral("description"), QString::fromUtf8(s.description));
    meta.insert(QStringLiteral("prefix"), QString::fromUtf8(s.prefix));
    meta.insert(QStringLiteral("height_mm"), s.heightMm);
    meta.insert(QStringLiteral("courtyard"),
                QJsonObject{{QStringLiteral("w"), s.courtyardW},
                            {QStringLiteral("h"), s.courtyardH}});
    meta.insert(QStringLiteral("reference_layer"), s.referenceLayer);
    meta.insert(QStringLiteral("symbol"), QString::fromUtf8(s.symbol));
    meta.insert(QStringLiteral("model3d"), QString::fromUtf8(s.model3d));
    meta.insert(QStringLiteral("tags"), tags);
    return QJsonObject{{QString::fromLatin1(pcb::kBlockMetaKey), meta}};
}

// ---------------------------------------------------------------- the parts
//
// Numbers are the published land patterns, stated once here so a reader can
// check them against a datasheet instead of measuring a drawing:
//   R_0603  IPC nominal 0603: two 0.80 × 0.95 mm pads on a 1.65 mm pitch,
//           body 1.6 × 0.8 mm, height 0.5 mm, courtyard 3.10 × 1.60 mm.
//   SOT23   three-lead SOT-23: 0.95 mm lead pitch, 0.60 × 0.70 mm pads,
//           body 2.90 × 1.30 mm, height 1.10 mm, courtyard 2.80 × 2.60 mm.
FootprintSpec specR0603()
{
    FootprintSpec s;
    s.name = "R_0603";
    s.description = "Resistor 0603, two pads on a 1.65 mm pitch";
    s.prefix = "R";
    s.symbol = "R";
    s.model3d = "R_0603_3D";
    s.heightMm = 0.5;
    s.courtyardW = 3.10;
    s.courtyardH = 1.60;
    s.referenceLayer = kTopCopper;
    s.tags = {QStringLiteral("resistor"), QStringLiteral("smd"), QStringLiteral("0603")};
    s.pads = {{"1", -0.825, 0.0, 0.80, 0.95, 0.0, pcb::PadShape::Rect},
              {"2", 0.825, 0.0, 0.80, 0.95, 0.0, pcb::PadShape::Rect}};
    // Body outline in two halves, as the land pattern draws it: the pads are
    // the copper, the overlay only suggests the body and marks pin 1.
    s.lines = {{-0.80, 0.40, 0.80, 0.40, 0.12, kTopOverlay},
               {-0.80, -0.40, 0.80, -0.40, 0.12, kTopOverlay},
               {-0.80, -0.40, -0.80, 0.40, 0.12, kTopOverlay},
               {0.80, -0.40, 0.80, 0.40, 0.12, kTopOverlay},
               {-1.10, 0.55, -0.95, 0.55, 0.12, kTopOverlay}};
    return s;
}

FootprintSpec specSot23()
{
    FootprintSpec s;
    s.name = "SOT23";
    s.description = "SOT-23, three leads on a 0.95 mm pitch (two on one side, one on the other)";
    s.prefix = "Q";
    s.symbol = "REG3";
    s.model3d = "SOT23_3D";
    s.heightMm = 1.10;
    s.courtyardW = 2.80;
    s.courtyardH = 2.60;
    s.referenceLayer = kTopCopper;
    s.tags = {QStringLiteral("transistor"), QStringLiteral("smd"), QStringLiteral("sot23")};
    s.pads = {{"1", -1.10, 0.95, 0.60, 0.70, 0.0, pcb::PadShape::Rect},
              {"2", -1.10, -0.95, 0.60, 0.70, 0.0, pcb::PadShape::Rect},
              {"3", 1.10, 0.0, 0.60, 0.70, 0.0, pcb::PadShape::Rect}};
    s.lines = {{-1.45, 0.65, 1.45, 0.65, 0.12, kTopOverlay},
               {-1.45, -0.65, 1.45, -0.65, 0.12, kTopOverlay},
               {-1.45, -0.65, -1.45, 0.65, 0.12, kTopOverlay},
               {1.45, -0.65, 1.45, 0.65, 0.12, kTopOverlay},
               {-1.75, 1.30, -1.55, 1.30, 0.12, kTopOverlay}};
    return s;
}

// Millimetre values are printed at the micrometre: the pad reader recovers them
// from drawn vertices, so a 0.80 mm side comes back as 0.8000000000000003. The
// model keeps the double; only the derived index is rounded, or every run would
// print float noise in a file meant to be read.
double round6(double v)
{
    return std::round(v * 1e6) / 1e6;
}

// Reads ONE saved library file back and states what the index must say about
// it. Returns false (with the reason) when the document does not carry what it
// was just given — that is the single-source check, executed every run.
bool entryFromFile(const QString& path, const QString& blockName, QJsonObject& entry,
                   QString& error)
{
    std::unique_ptr<Document> doc = NativeStore::load(path, error);
    if (!doc) {
        error = QStringLiteral("cannot read back %1: %2").arg(path, error);
        return false;
    }
    const BlockDef* def = doc->blockByName(blockName);
    if (!def) {
        error = QStringLiteral("%1 holds no block '%2' after saving").arg(path, blockName);
        return false;
    }
    pcb::FootprintEntry fp;
    if (!pcb::footprintMeta(def->meta, fp, &error))
        return false;
    const std::vector<pcb::FootprintPad> pads = pcb::readBlockPads(*def);
    if (pads.empty()) {
        error = QStringLiteral("%1: block '%2' carries no pad after saving")
                    .arg(path, blockName);
        return false;
    }
    QJsonArray tags;
    for (const QString& t : fp.tags)
        tags.append(t);
    QJsonArray padArr;
    for (const pcb::FootprintPad& p : pads) {
        padArr.append(QJsonObject{
            {QStringLiteral("designator"), p.designator},
            {QStringLiteral("centre"), QJsonArray{round6(p.centre.x), round6(p.centre.y)}},
            {QStringLiteral("size"), QJsonArray{round6(p.size.w), round6(p.size.h)}},
            {QStringLiteral("shape"), pcb::padShapeToken(p.shape)},
            {QStringLiteral("layer"), p.layer},
        });
    }
    // LIB-5: is the 3D file the footprint names actually beside its document?
    // (The reference is relative to the .vkd, exactly as a block reads it.)
    bool modelPresent = false;
    if (fp.model.stated()) {
        pcb::FootprintEntry withFile = fp;
        withFile.file = path;
        QString resolved;
        modelPresent = pcb::resolveFootprintModel(withFile, resolved, nullptr)
                    && QFileInfo::exists(resolved);
    }
    entry = QJsonObject{
        {QStringLiteral("name"), fp.name},
        {QStringLiteral("file"), QFileInfo(path).fileName()},
        {QStringLiteral("description"), fp.description},
        {QStringLiteral("prefix"), fp.prefix},
        {QStringLiteral("height_mm"), fp.heightMm},
        {QStringLiteral("courtyard"),
         QJsonObject{{QStringLiteral("w"), fp.courtyardW},
                     {QStringLiteral("h"), fp.courtyardH}}},
        {QStringLiteral("reference_layer"), fp.referenceLayer},
        {QStringLiteral("symbol"), fp.symbol},
        {QStringLiteral("model3d"), fp.model3d},
        // LIB-5: the 3D FILE reference (path + placement), the same shape the
        // .vkd carries, plus the two facts a consumer asks first — is it
        // stated, and is the file it names on disk.
        {QStringLiteral("model"), fp.model.stated() ? pcb::footprintModelMeta(fp.model)
                                                    : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("model_present"), modelPresent},
        {QStringLiteral("tags"), tags},
        {QStringLiteral("pads"), padArr},
    };
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    const QString outDir = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                    : QStringLiteral("share/footprints");
    QDir().mkpath(outDir);

    const std::vector<FootprintSpec> specs = {specR0603(), specSot23()};

    QJsonArray footprints;
    QJsonArray trio;
    int written = 0;
    for (const FootprintSpec& s : specs) {
        const QString name = QString::fromUtf8(s.name);
        Document doc;
        BlockDef* def = doc.createBlock(name, Vec2d{0.0, 0.0});
        for (const PadSpec& p : s.pads)
            addPad(def, p);
        for (const LineSpec& l : s.lines)
            addLine(def, l);
        def->meta = footprintMeta(s);

        const QString path = QDir(outDir).filePath(name + QStringLiteral(".vkd"));
        QString error;
        // Write FRESH: SQLite rewrites its pages in place, so saving over an
        // existing library file produces the same CONTENT with different bytes.
        // Removing first makes the shipped library byte-reproducible — run the
        // tool twice and `git status` stays clean, which is what "generated"
        // has to mean for a file that is committed.
        QFile::remove(path);
        QFile::remove(path + QStringLiteral("-wal"));
        QFile::remove(path + QStringLiteral("-shm"));
        if (!NativeStore::save(doc, path, error)) {
            fprintf(stderr, "footprintc: cannot write %s: %s\n", qPrintable(path),
                    qPrintable(error));
            return 1;
        }

        // The index entry comes from the FILE, not from `s`.
        QJsonObject entry;
        if (!entryFromFile(path, name, entry, error)) {
            fprintf(stderr, "footprintc: %s\n", qPrintable(error));
            return 1;
        }
        footprints.append(entry);
        trio.append(QJsonObject{
            {QStringLiteral("component"), name},
            {QStringLiteral("symbol"), entry.value(QStringLiteral("symbol"))},
            {QStringLiteral("footprint"), name},
            {QStringLiteral("model3d"), entry.value(QStringLiteral("model3d"))},
        });
        ++written;
    }

    QJsonObject index;
    index.insert(QStringLiteral("version"), 1);
    index.insert(QStringLiteral("generator"),
                 QStringLiteral("tools/footprints-gen.cpp (footprintc) — do not edit by hand"));
    index.insert(QStringLiteral("units"), QStringLiteral("mm"));
    index.insert(QStringLiteral("note"),
                 QStringLiteral("Each entry is read back from its own .vkd: the document is the "
                                "source of truth, this file is derived from it."));
    index.insert(QStringLiteral("footprints"), footprints);
    index.insert(QStringLiteral("trio"), trio);

    const QString indexPath = QDir(outDir).filePath(QStringLiteral("index.json"));
    QFile f(indexPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        fprintf(stderr, "footprintc: cannot write %s\n", qPrintable(indexPath));
        return 1;
    }
    // Indented: this file is meant to be READ and diffed in a review.
    f.write(QJsonDocument(index).toJson(QJsonDocument::Indented));
    f.close();

    printf("footprintc: %d footprints written to %s\n", written, qPrintable(outDir));
    return 0;
}
