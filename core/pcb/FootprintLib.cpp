#include "pcb/FootprintLib.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/NativeStore.h"
#include "io/altium/PcbLibBlock.h"
#include "pcb/LayerTable.h"

namespace viki {
namespace pcb {

const char* const kBlockMetaKey = "footprint";
const char* const kPadHoleKey = "pcb.hole";
const char* const kPadPlatedKey = "pcb.plated";

bool padPlatedFromTag(const QJsonValue& value, bool fallback)
{
    if (value.isUndefined() || value.isNull())
        return fallback;
    if (value.isBool())
        return value.toBool();
    if (value.isDouble())
        return value.toDouble() != 0.0;
    const QString s = value.toString().trimmed();
    if (s.isEmpty())
        return fallback;
    return !(s == QLatin1String("0") || s.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0);
}

namespace {

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

QString upper(const QString& s)
{
    return s.trimmed().toUpper();
}

QString extraString(const Entity& e, const char* key)
{
    return e.extra().value(QLatin1String(key)).toString();
}

// The mirror vocabulary of SYMBOL (sch/SymbolLib.cpp), kept in step with it:
// `Y` must state its Y scale explicitly, because a zero would read as "same as
// X", i.e. a 180 degree turn instead of a flip.
struct MirrorScale {
    double sx = 1.0;
    double sy = 0.0;
};

MirrorScale mirrorScale(const QString& mirror)
{
    const QString m = upper(mirror);
    if (m.isEmpty() || m == QLatin1String("NONE"))
        return {1.0, 0.0};
    if (m == QLatin1String("X"))
        return {1.0, -1.0};
    if (m == QLatin1String("Y"))
        return {-1.0, 1.0};
    if (m == QLatin1String("BOTH") || m == QLatin1String("XY"))
        return {-1.0, -1.0};
    return {1.0, 0.0};
}

QString courtyardText(const FootprintEntry& e)
{
    if (e.courtyardW <= 0.0 || e.courtyardH <= 0.0)
        return QStringLiteral("none");
    return QStringLiteral("%1x%2").arg(e.courtyardW, 0, 'f', 3).arg(e.courtyardH, 0, 'f', 3);
}

} // namespace

// ------------------------------------------------------------------- roots

QStringList footprintRoots()
{
    QStringList roots;
    const auto add = [&roots](const QString& dir) {
        if (dir.isEmpty())
            return;
        const QString clean = QDir(dir).absolutePath();
        if (!roots.contains(clean))
            roots.push_back(clean);
    };

    const QByteArray env = qgetenv("VIKICAD_FOOTPRINTS");
    if (!env.isEmpty())
        for (const QString& part : QString::fromLocal8Bit(env).split(QLatin1Char(':'),
                                                                     Qt::SkipEmptyParts))
            add(part);

    if (QCoreApplication::instance()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        // Install layout: <prefix>/bin/../share/vikicad/footprints.
        add(appDir + QStringLiteral("/../share/vikicad/footprints"));
        // Build layout: build/debug/cli → repository root/share/footprints.
        add(appDir + QStringLiteral("/../../../share/footprints"));
    }
#ifdef VIKICAD_FOOTPRINT_DIR
    add(QString::fromUtf8(VIKICAD_FOOTPRINT_DIR));
#endif
    add(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/vikicad/footprints"));
    return roots;
}

// -------------------------------------------------------------- the metadata

bool footprintMeta(const QJsonObject& blockMeta, FootprintEntry& out, QString* error)
{
    const QJsonValue v = blockMeta.value(QLatin1String(kBlockMetaKey));
    if (!v.isObject()) {
        if (error)
            *error = QStringLiteral("the block carries no '%1' object in its metadata")
                         .arg(QLatin1String(kBlockMetaKey));
        return false;
    }
    const QJsonObject o = v.toObject();
    out.name = o.value(QStringLiteral("name")).toString();
    if (out.name.isEmpty()) {
        if (error)
            *error = QStringLiteral("the '%1' metadata names no 'name'")
                         .arg(QLatin1String(kBlockMetaKey));
        return false;
    }
    if (!o.value(QStringLiteral("height_mm")).isDouble()) {
        if (error)
            *error = QStringLiteral("footprint '%1' states no 'height_mm' (millimetres)")
                         .arg(out.name);
        return false;
    }
    out.heightMm = o.value(QStringLiteral("height_mm")).toDouble();
    out.description = o.value(QStringLiteral("description")).toString();
    out.prefix = o.value(QStringLiteral("prefix")).toString();
    out.symbol = o.value(QStringLiteral("symbol")).toString();
    out.model3d = o.value(QStringLiteral("model3d")).toString();
    out.referenceLayer = o.value(QStringLiteral("reference_layer")).toInt(0);
    if (const QJsonValue c = o.value(QStringLiteral("courtyard")); c.isObject()) {
        const QJsonObject cy = c.toObject();
        out.courtyardW = cy.value(QStringLiteral("w")).toDouble();
        out.courtyardH = cy.value(QStringLiteral("h")).toDouble();
        // LIB-6: the MIN corner, when the block states it. An older bag says
        // w/h only, and `courtyardOrigin` stays false so a reader can say
        // "assumed centred" instead of pretending it knows.
        if (cy.contains(QStringLiteral("x")) && cy.contains(QStringLiteral("y"))) {
            out.courtyardX = cy.value(QStringLiteral("x")).toDouble();
            out.courtyardY = cy.value(QStringLiteral("y")).toDouble();
            out.courtyardOrigin = true;
        }
        // LIB-10: WHICH layer the rectangle was read from, and which one a
        // fallback rejected. Absent in a bag written before this card — the
        // strings stay empty and no report pretends to know.
        out.courtyardLayer = cy.value(QStringLiteral("layer")).toString();
        out.courtyardRejectedLayer = cy.value(QStringLiteral("rejected_layer")).toString();
    }
    // The 3D model is OPTIONAL: a bag that states none reads as "no model", not
    // as an error (most libraries have none, and a footprint without a body is
    // a usable footprint).
    out.model = FootprintModelRef{};
    footprintModelFromMeta(o, out.model);
    for (const QJsonValue& t : o.value(QStringLiteral("tags")).toArray())
        out.tags << t.toString();
    return true;
}

// ------------------------------------------------------------- the 3D model

QJsonObject footprintModelMeta(const FootprintModelRef& m)
{
    QJsonObject o;
    o.insert(QStringLiteral("path"), m.path);
    o.insert(QStringLiteral("scale"), QJsonArray{m.scaleX, m.scaleY, m.scaleZ});
    o.insert(QStringLiteral("offset"), QJsonArray{m.offsetX, m.offsetY, m.offsetZ});
    o.insert(QStringLiteral("rotation"), QJsonArray{m.rotateX, m.rotateY, m.rotateZ});
    o.insert(QStringLiteral("rotation2d"), m.rotate2d);
    o.insert(QStringLiteral("model_type"), m.modelType);
    o.insert(QStringLiteral("checksum"), double(m.checksum));
    o.insert(QStringLiteral("source"), m.source);
    o.insert(QStringLiteral("id"), m.id);
    o.insert(QStringLiteral("embedded"), m.embedded);
    return o;
}

namespace {

// One xyz triple out of the bag, with the defaults the format states: scale 1,
// offset 0, rotation 0. A short array keeps whatever components it names.
void readTriple(const QJsonObject& o, const char* key, double& x, double& y, double& z,
                double dx, double dy, double dz)
{
    x = dx;
    y = dy;
    z = dz;
    const QJsonArray a = o.value(QLatin1String(key)).toArray();
    if (a.size() > 0 && a.at(0).isDouble())
        x = a.at(0).toDouble();
    if (a.size() > 1 && a.at(1).isDouble())
        y = a.at(1).toDouble();
    if (a.size() > 2 && a.at(2).isDouble())
        z = a.at(2).toDouble();
}

} // namespace

bool footprintModelFromMeta(const QJsonObject& footprintBag, FootprintModelRef& out)
{
    const QJsonValue v = footprintBag.value(QStringLiteral("model"));
    if (!v.isObject())
        return false;
    const QJsonObject o = v.toObject();
    FootprintModelRef m;
    m.path = o.value(QStringLiteral("path")).toString();
    readTriple(o, "scale", m.scaleX, m.scaleY, m.scaleZ, 1.0, 1.0, 1.0);
    readTriple(o, "offset", m.offsetX, m.offsetY, m.offsetZ, 0.0, 0.0, 0.0);
    readTriple(o, "rotation", m.rotateX, m.rotateY, m.rotateZ, 0.0, 0.0, 0.0);
    m.rotate2d = o.value(QStringLiteral("rotation2d")).toDouble(0.0);
    m.modelType = o.value(QStringLiteral("model_type")).toInt(0);
    m.checksum = quint32(o.value(QStringLiteral("checksum")).toDouble(0.0));
    m.source = o.value(QStringLiteral("source")).toString();
    m.id = o.value(QStringLiteral("id")).toString();
    m.embedded = o.value(QStringLiteral("embedded")).toBool(false);
    out = m;
    return m.stated();
}

bool resolveFootprintModel(const FootprintEntry& entry, QString& out, QString* error)
{
    out.clear();
    if (!entry.model.stated()) {
        if (error)
            *error = QStringLiteral("footprint '%1' states no 3D model").arg(entry.name);
        return false;
    }
    const QString path = entry.model.path.trimmed();
    // KiCad writes `${KICAD9_3DMODEL_DIR}/…` and `${KIPRJMOD}/…`. This build has
    // no such search paths, and expanding one to a guess would point at a file
    // that is not the model: refuse by name instead.
    if (path.contains(QLatin1String("${"))) {
        if (error)
            *error = QStringLiteral("the model path '%1' states a variable, and this build "
                                    "resolves no variable path").arg(path);
        return false;
    }
    if (QFileInfo(path).isAbsolute()) {
        out = QDir::cleanPath(path);
        return true;
    }
    if (entry.file.isEmpty()) {
        if (error)
            *error = QStringLiteral("footprint '%1' names the model '%2' but has no file of its "
                                    "own to resolve it against").arg(entry.name, path);
        return false;
    }
    out = QDir::cleanPath(QFileInfo(entry.file).absoluteDir().filePath(path));
    return true;
}

QString footprintModelText(const FootprintEntry& entry)
{
    if (!entry.model.stated())
        return QStringLiteral("model3d: none (this footprint states no 3D reference)");
    const FootprintModelRef& m = entry.model;
    QString target;
    QString why;
    const bool resolved = resolveFootprintModel(entry, target, &why);
    const bool present = resolved && QFileInfo::exists(target);
    if (!resolved)
        target = QStringLiteral("(%1)").arg(why);
    else if (!present)
        target = QStringLiteral("%1 (file MISSING)").arg(target);
    return QStringLiteral("model3d: %1 — %2, offset %3,%4,%5 mm, rot %6/%7/%8 deg, scale "
                          "%9/%10/%11%12 — file: %13")
        .arg(m.path.isEmpty() ? QStringLiteral("(unnamed)") : m.path,
             m.source.isEmpty() ? QStringLiteral("source unstated") : m.source)
        .arg(m.offsetX, 0, 'f', 3)
        .arg(m.offsetY, 0, 'f', 3)
        .arg(m.offsetZ, 0, 'f', 3)
        .arg(m.rotateX, 0, 'f', 2)
        .arg(m.rotateY, 0, 'f', 2)
        .arg(m.rotateZ, 0, 'f', 2)
        .arg(m.scaleX, 0, 'f', 3)
        .arg(m.scaleY, 0, 'f', 3)
        .arg(m.scaleZ, 0, 'f', 3)
        .arg(m.embedded ? QStringLiteral(" · body carried with the source library") : QString())
        .arg(target);
}

// ----------------------------------------------------------------- the pads

std::vector<FootprintPad> readBlockPads(const BlockDef& def)
{
    std::vector<FootprintPad> pads;
    for (const auto& e : def.entities) {
        if (extraString(*e, "pcb.role") != QLatin1String("pad"))
            continue;
        PadFrame frame;
        if (!padFrame(*e, frame)) {
            // A pad whose drawn outline is not one the reader draws (a hand-made
            // block) is named, never guessed: the caller reports the count.
            continue;
        }
        FootprintPad pad;
        pad.designator = extraString(*e, "pcb.pad");
        pad.centre = frame.centre;
        pad.rotationDeg = frame.rotation * 180.0 / M_PI;
        pad.shape = frame.shape;
        pad.size = frame.size;
        pad.layer = frame.altiumLayer;
        // A DRILL is stated on the pad itself and is read with the NUMERIC
        // accessor: `toString()` on a number renders "", and a hole read as ""
        // would be a hole read as none (the mistake pcb/PadStack.h and the DRC
        // already paid for). 0 = the source states none.
        const QJsonValue hole = e->extra().value(QLatin1String(kPadHoleKey));
        if (hole.isDouble())
            pad.holeMm = hole.toDouble();
        // THE PLATED STATE (card LIB-9), with an ABSENT tag meaning PLATED: a
        // `.vkd` written before this card states nothing, and a pad with no hole
        // is plated by definition of the question being asked.
        pad.plated = padPlatedFromTag(e->extra().value(QLatin1String(kPadPlatedKey)), true);
        pads.push_back(std::move(pad));
    }
    std::stable_sort(pads.begin(), pads.end(), [](const FootprintPad& a, const FootprintPad& b) {
        bool oka = false, okb = false;
        const int na = a.designator.toInt(&oka);
        const int nb = b.designator.toInt(&okb);
        if (oka && okb)
            return na < nb;
        if (oka != okb)
            return oka;
        return a.designator < b.designator;
    });
    return pads;
}

// -------------------------------------------------------------- the library

FootprintLibrary scanFootprintLibrary(const QStringList& roots)
{
    FootprintLibrary lib;
    lib.roots = roots.isEmpty() ? footprintRoots() : roots;

    std::map<QString, QString> seen; // name -> file that provided it
    for (const QString& root : lib.roots) {
        const QDir dir(root);
        if (!dir.exists())
            continue;

        std::vector<FootprintEntry> fromRoot;
        QFile indexFile(dir.filePath(QStringLiteral("index.json")));
        if (indexFile.open(QIODevice::ReadOnly)) {
            QJsonParseError err{};
            const QJsonDocument jd = QJsonDocument::fromJson(indexFile.readAll(), &err);
            indexFile.close();
            if (err.error != QJsonParseError::NoError) {
                lib.warnings.append(
                    QStringLiteral("%1/index.json: %2").arg(root, err.errorString()));
            } else {
                const QJsonArray arr =
                    jd.object().value(QStringLiteral("footprints")).toArray();
                for (const QJsonValue& v : arr) {
                    const QJsonObject o = v.toObject();
                    FootprintEntry e;
                    e.name = o.value(QStringLiteral("name")).toString();
                    if (e.name.isEmpty())
                        continue;
                    e.file = o.value(QStringLiteral("file")).toString();
                    e.description = o.value(QStringLiteral("description")).toString();
                    e.prefix = o.value(QStringLiteral("prefix")).toString();
                    e.heightMm = o.value(QStringLiteral("height_mm")).toDouble();
                    e.referenceLayer = o.value(QStringLiteral("reference_layer")).toInt(0);
                    e.symbol = o.value(QStringLiteral("symbol")).toString();
                    e.model3d = o.value(QStringLiteral("model3d")).toString();
                    // LIB-7: the index also states the 3D FILE reference (the
                    // shape the block carries), and reading it here is what
                    // makes an indexed entry answer the same thing its block
                    // does. An entry that states `null` (the shipped library
                    // does) leaves `model` empty, exactly as a block without a
                    // model does — no assumption either way.
                    if (const QJsonValue modelValue = o.value(QStringLiteral("model"));
                        modelValue.isObject()) {
                        QJsonObject bag;
                        bag.insert(QStringLiteral("model"), modelValue);
                        footprintModelFromMeta(bag, e.model);
                    }
                    if (const QJsonValue c = o.value(QStringLiteral("courtyard")); c.isObject()) {
                        const QJsonObject cy = c.toObject();
                        e.courtyardW = cy.value(QStringLiteral("w")).toDouble();
                        e.courtyardH = cy.value(QStringLiteral("h")).toDouble();
                        if (cy.contains(QStringLiteral("x")) && cy.contains(QStringLiteral("y"))) {
                            e.courtyardX = cy.value(QStringLiteral("x")).toDouble();
                            e.courtyardY = cy.value(QStringLiteral("y")).toDouble();
                            e.courtyardOrigin = true;
                        }
                        // LIB-10: the layer the rectangle was read from travels
                        // through index.json exactly as the block states it.
                        e.courtyardLayer = cy.value(QStringLiteral("layer")).toString();
                        e.courtyardRejectedLayer =
                            cy.value(QStringLiteral("rejected_layer")).toString();
                    }
                    for (const QJsonValue& t : o.value(QStringLiteral("tags")).toArray())
                        e.tags << t.toString();
                    if (!e.file.isEmpty() && !QFileInfo(e.file).isAbsolute())
                        e.file = dir.filePath(e.file);
                    if (e.file.isEmpty() || !QFileInfo::exists(e.file)) {
                        lib.warnings.append(
                            QStringLiteral("footprint '%1': file '%2' is missing in %3")
                                .arg(e.name, e.file, root));
                        continue;
                    }
                    fromRoot.push_back(std::move(e));
                }
            }
        }

        // Every *.vkd of the folder, for whatever the index does not name — a
        // footprint dropped in by hand is usable through its own block metadata,
        // the index is not a lock.
        const QStringList vkds = dir.entryList({QStringLiteral("*.vkd")}, QDir::Files, QDir::Name);
        for (const QString& name : vkds) {
            const QString file = dir.filePath(name);
            QString error;
            std::unique_ptr<Document> doc = NativeStore::load(file, error);
            if (!doc) {
                lib.warnings.append(QStringLiteral("%1: %2").arg(file, error));
                continue;
            }
            for (const auto& def : doc->blocks()) {
                if (std::any_of(fromRoot.begin(), fromRoot.end(),
                                [&def, &file](const FootprintEntry& e) {
                                    return e.name == def->name && e.file == file;
                                }))
                    continue;
                FootprintEntry e;
                QString metaError;
                if (!footprintMeta(def->meta, e, &metaError)) {
                    lib.warnings.append(QStringLiteral("%1: block '%2': %3")
                                            .arg(file, def->name, metaError));
                    continue;
                }
                e.name = def->name;
                e.file = file;
                fromRoot.push_back(std::move(e));
            }
        }

        for (FootprintEntry& e : fromRoot) {
            const auto it = seen.find(e.name);
            if (it != seen.end()) {
                lib.warnings.append(QStringLiteral("footprint '%1' shadowed: %2 wins over %3")
                                        .arg(e.name, it->second, e.file));
                continue;
            }
            seen.emplace(e.name, e.file);
            if (e.description.isEmpty())
                e.description = QFileInfo(e.file).fileName();
            lib.entries.push_back(std::move(e));
        }
    }

    std::sort(lib.entries.begin(), lib.entries.end(),
              [](const FootprintEntry& a, const FootprintEntry& b) { return a.name < b.name; });
    return lib;
}

const FootprintEntry* findFootprint(const FootprintLibrary& lib, const QString& name)
{
    for (const FootprintEntry& e : lib.entries)
        if (e.name.compare(name, Qt::CaseInsensitive) == 0)
            return &e;
    return nullptr;
}

FootprintDefinition loadFootprint(const FootprintEntry& entry)
{
    FootprintDefinition def;
    def.entry = entry;
    QString error;
    def.document = NativeStore::load(entry.file, error);
    if (!def.document) {
        def.error = QStringLiteral("cannot read %1: %2").arg(entry.file, error);
        return def;
    }
    const BlockDef* block = def.document->blockByName(entry.name);
    if (!block) {
        def.error = QStringLiteral("%1 holds no block named '%2'").arg(entry.file, entry.name);
        return def;
    }
    def.basePoint = block->basePoint;
    def.entities = int(block->entities.size());
    def.pads = readBlockPads(*block);
    // The block's own metadata wins over the index when the index is silent
    // (an entry could come from index.json with only a name), and it is the
    // place a caller can check the two against each other.
    FootprintEntry fromBlock;
    QString metaError;
    if (footprintMeta(block->meta, fromBlock, &metaError)) {
        if (def.entry.heightMm <= 0.0)
            def.entry.heightMm = fromBlock.heightMm;
        if (def.entry.courtyardW <= 0.0) {
            def.entry.courtyardW = fromBlock.courtyardW;
            def.entry.courtyardH = fromBlock.courtyardH;
        }
        if (!def.entry.courtyardOrigin && fromBlock.courtyardOrigin) {
            def.entry.courtyardX = fromBlock.courtyardX;
            def.entry.courtyardY = fromBlock.courtyardY;
            def.entry.courtyardOrigin = true;
        }
        if (def.entry.courtyardLayer.isEmpty())
            def.entry.courtyardLayer = fromBlock.courtyardLayer;
        if (def.entry.courtyardRejectedLayer.isEmpty())
            def.entry.courtyardRejectedLayer = fromBlock.courtyardRejectedLayer;
        if (def.entry.prefix.isEmpty())
            def.entry.prefix = fromBlock.prefix;
        if (def.entry.symbol.isEmpty())
            def.entry.symbol = fromBlock.symbol;
        if (def.entry.model3d.isEmpty())
            def.entry.model3d = fromBlock.model3d;
        if (def.entry.referenceLayer == 0)
            def.entry.referenceLayer = fromBlock.referenceLayer;
        if (def.entry.tags.isEmpty())
            def.entry.tags = fromBlock.tags;
    }
    def.ok = true;
    return def;
}

// ---------------------------------------------------------------- insertion

Xform2d footprintPlacementXform(const FootprintPlacement& pl, const Vec2d& base)
{
    const MirrorScale s = mirrorScale(pl.mirror);
    Xform2d scale;
    scale.a = s.sx;
    scale.d = s.sy == 0.0 ? s.sx : s.sy;
    return Xform2d::translation(pl.position)
        .compose(Xform2d::rotation(pl.rotationDeg * M_PI / 180.0))
        .compose(scale)
        .compose(Xform2d::translation(base * -1.0));
}

namespace {

// The next free designator for `prefix`, read from the tags the board already
// carries (and from the Components6 table when the document has one — a part
// can be named there and carry no entity yet).
QString nextDesignator(const Document& doc, const QString& prefix)
{
    const QString p = prefix.isEmpty() ? QStringLiteral("U") : prefix;
    QRegularExpression re(QStringLiteral("^%1(\\d+)$").arg(QRegularExpression::escape(p)),
                          QRegularExpression::CaseInsensitiveOption);
    int maxN = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const auto m = re.match(extraString(*e, "pcb.comp").trimmed());
        if (m.hasMatch())
            maxN = std::max(maxN, m.captured(1).toInt());
    }
    if (doc.hasPcbComponents()) {
        for (const QJsonValue& v :
             doc.pcbComponents().value(QStringLiteral("components")).toArray()) {
            const auto m = re.match(v.toObject().value(QStringLiteral("designator")).toString());
            if (m.hasMatch())
                maxN = std::max(maxN, m.captured(1).toInt());
        }
    }
    return p + QString::number(maxN + 1);
}

} // namespace

namespace {
// Defined after insertFootprint; declared here because the library path and the
// .PcbLib path pour through the same code.
FootprintInsertResult pourBlock(Document& doc, const BlockDef& block, const FootprintEntry& entry,
                                const FootprintPlacement& pl);
}

FootprintInsertResult insertFootprint(Document& doc, const FootprintPlacement& pl)
{
    FootprintInsertResult res;
    const FootprintLibrary lib = scanFootprintLibrary();
    const FootprintEntry* entry = findFootprint(lib, pl.name);
    if (!entry) {
        QStringList names;
        for (const FootprintEntry& e : lib.entries)
            names << e.name;
        res.error = QStringLiteral("no footprint '%1' in the library (%2) — %3")
                        .arg(pl.name,
                             names.isEmpty() ? QStringLiteral("empty")
                                             : names.join(QLatin1Char(' ')),
                             lib.roots.isEmpty()
                                 ? QStringLiteral("no library folder is configured")
                                 : lib.roots.join(QLatin1Char(':')));
        return res;
    }
    const FootprintDefinition def = loadFootprint(*entry);
    if (!def.ok) {
        res.error = def.error;
        return res;
    }
    const BlockDef* block = def.document->blockByName(entry->name);
    if (!block) {
        res.error = QStringLiteral("footprint '%1' holds no entity to pour").arg(entry->name);
        return res;
    }
    return pourBlock(doc, *block, *entry, pl);
}

namespace {

// THE POUR, once for both sources of a footprint: a library `.vkd` block
// (insertFootprint) and a block built in memory from an Altium library
// (insertPcbLibFootprint). One block in, one set of entities out — the same
// tags, the same transaction rule, so "a part placed from the library" and "a
// part placed from a .PcbLib" cannot mean two different things on the board.
FootprintInsertResult pourBlock(Document& doc, const BlockDef& block, const FootprintEntry& entry,
                                const FootprintPlacement& pl)
{
    FootprintInsertResult res;
    if (block.entities.empty()) {
        res.error = QStringLiteral("footprint '%1' holds no entity to pour").arg(entry.name);
        return res;
    }
    const QString ref = pl.designator.isEmpty() ? nextDesignator(doc, entry.prefix)
                                                : upper(pl.designator);
    if (ref.isEmpty()) {
        res.error = QStringLiteral("footprint '%1' states no 'prefix' — name a designator "
                                   "explicitly").arg(entry.name);
        return res;
    }

    const Xform2d xf = footprintPlacementXform(pl, block.basePoint);
    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("FOOTPRINT"));

    for (const auto& src : block.entities) {
        std::unique_ptr<Entity> e = src->clone();
        const QString role = extraString(*e, "pcb.role");
        const int altiumLayer = e->extra().value(QStringLiteral("pcb.layer")).toInt(0);
        const QString padName = extraString(*e, "pcb.pad");
        e->transform(xf);
        if (altiumLayer > 0)
            e->setLayerId(ensureBoardLayer(doc, altiumLayer));
        e->setExtraValue(QStringLiteral("pcb.comp"), ref);
        e->setExtraValue(QStringLiteral("pcb.net"), QString());
        if (role == QLatin1String("pad")) {
            PadFrame frame;
            if (padFrame(*e, frame)) {
                FootprintPad pad;
                pad.designator = padName;
                pad.centre = frame.centre;
                pad.rotationDeg = frame.rotation * 180.0 / M_PI;
                pad.shape = frame.shape;
                pad.size = frame.size;
                pad.layer = altiumLayer;
                res.pads.push_back(std::move(pad));
            }
            ++res.entities;
        } else {
            ++res.tracks;
            ++res.entities;
        }
        doc.addEntity(std::move(e));
    }

    // The designator text: a board part is visible by its refdes, and the
    // .PcbDoc model states it as a `pcb.role="designator"` text with `pcb.comp`
    // (io/PcbDocIo.h). Placed above the pads, on the top overlay.
    if (!res.pads.empty()) {
        double maxY = res.pads.front().centre.y;
        double minX = res.pads.front().centre.x;
        for (const FootprintPad& p : res.pads) {
            maxY = std::max(maxY, p.centre.y);
            minX = std::min(minX, p.centre.x);
        }
        auto text = std::make_unique<TextEntity>(Vec2d{minX, maxY + 1.2}, 1.0, 0.0, ref);
        text->hAlign = TextHAlign::Center;
        text->setLayerId(ensureBoardLayer(doc, 33));
        text->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("designator"));
        text->setExtraValue(QStringLiteral("pcb.text"), ref);
        text->setExtraValue(QStringLiteral("pcb.comp"), ref);
        text->setExtraValue(QStringLiteral("pcb.net"), QString());
        text->setExtraValue(QStringLiteral("pcb.layer"), 33);
        doc.addEntity(std::move(text));
        ++res.entities;
    }

    // The Components6 table names the part's origin and its PATTERN. A board
    // that carries one gets its row (the export reads it); a document that
    // carries none is left alone and the fact is stated.
    if (doc.hasPcbComponents()) {
        QJsonObject table = doc.pcbComponents();
        QJsonArray rows = table.value(QStringLiteral("components")).toArray();
        QJsonObject row{
            {QStringLiteral("designator"), ref},
            {QStringLiteral("pattern"), entry.name},
            {QStringLiteral("altiumLayer"),
             entry.referenceLayer > 0 ? entry.referenceLayer : 1},
            {QStringLiteral("x"), pl.position.x},
            {QStringLiteral("y"), pl.position.y},
            {QStringLiteral("rotation"), pl.rotationDeg},
        };
        if (const Layer* l = doc.layer(ensureBoardLayer(
                doc, entry.referenceLayer > 0 ? entry.referenceLayer : 1)))
            row[QStringLiteral("layer")] = l->name;
        rows.append(row);
        table[QStringLiteral("components")] = rows;
        doc.setPcbComponents(table);
    } else {
        res.notes << QStringLiteral("the document carries no pcb_components table: the part is "
                                    "placed, no Components6 row was written");
    }

    if (ownedTx)
        doc.commitTransaction();

    res.ok = true;
    res.blockName = entry.name;
    res.designator = ref;
    return res;
}

} // namespace

// ------------------------------------------------------------------ .PcbLib

FootprintInsertResult insertPcbLibFootprint(Document& doc, const PcbLibFootprint& fp,
                                            const FootprintPlacement& pl)
{
    FootprintInsertResult res;
    BlockDef block;
    const PcbLibBlockResult built = buildPcbLibBlock(fp, block);
    if (!built.ok) {
        res.error = QStringLiteral("footprint '%1' (from the Altium library) cannot be poured: %2")
                        .arg(fp.name, built.error);
        return res;
    }
    // What the library states ABOUT the footprint, in the shape the pour reads
    // (name, height, courtyard, the copper side). Read back from the metadata bag
    // the bridge just wrote — not restated here, so the two cannot disagree.
    FootprintEntry entry;
    QString metaError;
    footprintMeta(block.meta, entry, &metaError);
    if (entry.name.isEmpty()) {
        res.error = QStringLiteral("footprint '%1': the block built from the library states no "
                                   "name (%2)").arg(fp.name, metaError);
        return res;
    }
    if (entry.description.isEmpty())
        entry.description = fp.description;

    const FootprintInsertResult poured = pourBlock(doc, block, entry, pl);
    res = poured;
    res.notes = built.notes + res.notes;
    return res;
}

// -------------------------------------------------------------- text views

QString footprintTrioText(const FootprintEntry& e)
{
    const QString sym = e.symbol.isEmpty() ? QStringLiteral("(unstated)") : e.symbol;
    const QString model = e.model3d.isEmpty() ? QStringLiteral("(unstated)") : e.model3d;
    return QStringLiteral("trio %1: symbol=%2 footprint=%3 model3d=%4")
        .arg(e.name, sym, e.name, model);
}

QString footprintListText(const FootprintLibrary& lib)
{
    QStringList out;
    out << QStringLiteral("footprint library: roots=%1 footprints=%2")
               .arg(lib.roots.size())
               .arg(lib.entries.size());
    for (const QString& r : lib.roots)
        out << QStringLiteral("root %1").arg(r);
    for (const FootprintEntry& e : lib.entries) {
        const int pads = [&e] {
            const FootprintDefinition d = loadFootprint(e);
            return d.ok ? int(d.pads.size()) : -1;
        }();
        out << QStringLiteral("footprint %1 prefix=%2 height=%3 courtyard=%4 pads=%5: %6 (%7)")
                   .arg(e.name.leftJustified(14), e.prefix.isEmpty() ? QStringLiteral("-") : e.prefix,
                        QStringLiteral("%1").arg(e.heightMm, 0, 'f', 3), courtyardText(e))
                   .arg(pads)
                   .arg(e.description, QFileInfo(e.file).fileName());
        out << QStringLiteral("  %1").arg(footprintTrioText(e));
        out << QStringLiteral("  %1").arg(footprintModelText(e));
    }
    for (const QString& w : lib.warnings)
        out << QStringLiteral("warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

QString footprintInfoText(const FootprintDefinition& def)
{
    if (!def.ok)
        return QStringLiteral("footprint: %1").arg(def.error);
    const FootprintEntry& e = def.entry;
    QStringList out;
    out << QStringLiteral("footprint %1 — %2").arg(e.name, e.description);
    out << QStringLiteral("file: %1 base=%2 height=%3 courtyard=%4 refLayer=%5 prefix=%6")
               .arg(e.file, coord(def.basePoint))
               .arg(QStringLiteral("%1").arg(e.heightMm, 0, 'f', 3), courtyardText(e))
               .arg(e.referenceLayer > 0 ? pcbLayerField(e.referenceLayer)
                                         : QStringLiteral("?"),
                    e.prefix.isEmpty() ? QStringLiteral("-") : e.prefix);
    out << footprintTrioText(e);
    out << footprintModelText(e);
    out << QStringLiteral("entities=%1 pads=%2").arg(def.entities).arg(def.pads.size());
    for (const FootprintPad& p : def.pads)
        out << QStringLiteral("  pad %1 at %2 size=%3x%4 shape=%5 layer=%6 rot=%7")
                   .arg(p.designator, coord(p.centre))
                   .arg(p.size.w, 0, 'f', 3)
                   .arg(p.size.h, 0, 'f', 3)
                   .arg(padShapeToken(p.shape), pcbLayerField(p.layer))
                   .arg(p.rotationDeg, 0, 'f', 1);
    if (def.pads.empty())
        out << QStringLiteral("  (no pad — this block carries no pcb.role=\"pad\" entity)");
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
