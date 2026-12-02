#include "io/ComponentLibrary.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <memory>

#include "io/NativeStore.h"

// See io/ComponentLibrary.h for the layout and the contract.
namespace viki {
namespace io {
namespace {

QJsonObject readJsonObject(const QString& path, QString* error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QJsonParseError parse{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &parse);
    f.close();
    if (parse.error != QJsonParseError::NoError) {
        if (error)
            *error = QStringLiteral("%1: %2").arg(path, parse.errorString());
        return {};
    }
    if (!doc.isObject()) {
        if (error)
            *error = QStringLiteral("%1 does not hold a JSON object").arg(path);
        return {};
    }
    return doc.object();
}

// The auto-designator prefix a symbol's own designator states: "IC?" -> "IC",
// "J?" -> "J", "" when the source states none.
QString prefixOfDesignator(const QString& designator)
{
    QString out;
    for (const QChar c : designator) {
        if (c.isLetterOrNumber())
            out.append(c);
        else
            break;
    }
    return out;
}

double round6(double v)
{
    return std::round(v * 1e6) / 1e6;
}

} // namespace

QString libraryFileStem(const QString& name)
{
    QString out;
    out.reserve(name.size());
    for (const QChar c : name) {
        if (c.isLetterOrNumber() || c == QLatin1Char('.') || c == QLatin1Char('_')
            || c == QLatin1Char('-'))
            out.append(c);
        else
            out.append(QLatin1Char('_'));
    }
    if (out.isEmpty())
        out = QStringLiteral("footprint");
    return out;
}

bool writeFootprintDocument(NativeFootprint& footprint, const QString& folder,
                            const pcb::FootprintModelRef& model, NativeFootprintWrite* out,
                            QString* error)
{
    const QString sub = QDir(folder).filePath(QStringLiteral("footprints"));
    if (!QDir().mkpath(sub)) {
        *error = QStringLiteral("cannot create the folder '%1'").arg(sub);
        return false;
    }
    // The block is consumed by the write (its entities are unique_ptrs): the
    // caller hands the footprint over, and reads its NAME back from `out`.
    BlockDef& block = footprint.block;
    // The 3D reference travels in the block's own metadata bag — the place
    // pcb/FootprintLib.h reads it from, never a side channel.
    QJsonObject bag = block.meta.value(QLatin1String(pcb::kBlockMetaKey)).toObject();
    if (model.stated())
        bag[QStringLiteral("model")] = pcb::footprintModelMeta(model);
    else
        bag.remove(QStringLiteral("model"));
    block.meta[QString::fromLatin1(pcb::kBlockMetaKey)] = bag;

    const QString path = QDir(sub).filePath(libraryFileStem(footprint.name) + QStringLiteral(".vkd"));
    Document doc;
    BlockDef* def = doc.createBlock(block.name, block.basePoint);
    def->entities = std::move(block.entities);
    def->meta = block.meta;
    QString saveError;
    if (!NativeStore::save(doc, path, saveError)) {
        *error = QStringLiteral("cannot write '%1': %2").arg(path, saveError);
        return false;
    }

    // RE-READ: the pads and the model reference are what the pour, FOOTLIB and
    // FOOTPRINT3D will read. A document that comes back weaker than it was
    // handed in is refused, not reported.
    std::unique_ptr<Document> back = NativeStore::load(path, saveError);
    const BlockDef* reread = back ? back->blockByName(footprint.name) : nullptr;
    if (!reread) {
        *error = QStringLiteral("'%1' does not read back with a block '%2' (%3)")
                     .arg(path, footprint.name, saveError);
        return false;
    }
    const std::vector<pcb::FootprintPad> pads = pcb::readBlockPads(*reread);
    if (int(pads.size()) != footprint.pads) {
        *error = QStringLiteral("'%1' reads back %2 pad(s) where the source states %3")
                     .arg(path)
                     .arg(pads.size())
                     .arg(footprint.pads);
        return false;
    }
    pcb::FootprintEntry check;
    QString metaError;
    const bool metaOk = pcb::footprintMeta(reread->meta, check, &metaError);
    if (model.stated() && (!metaOk || check.model.path != model.path)) {
        *error = QStringLiteral("'%1' does not carry the 3D reference back (stated '%2', read "
                                "'%3'%4)")
                     .arg(path, model.path, check.model.path)
                     .arg(metaOk ? QString() : QStringLiteral("; %1").arg(metaError));
        return false;
    }
    if (out) {
        out->path = path;
        out->name = footprint.name;
        out->entities = int(reread->entities.size());
        out->pads = int(pads.size());
        out->modelRef = model.stated() ? model.path : QString();
    }
    return true;
}

bool writeSymbolDocument(const NativeSymbol& symbol, const QString& folder,
                         NativeSymbolWrite* out, QString* error)
{
    const QString sub = QDir(folder).filePath(QStringLiteral("symbols"));
    if (!QDir().mkpath(sub)) {
        *error = QStringLiteral("cannot create the folder '%1'").arg(sub);
        return false;
    }
    BlockDef block;
    const SymbolBridgeResult bridged = buildSymbolBlock(symbol, block);
    if (!bridged.ok) {
        *error = bridged.error;
        return false;
    }
    const QString path = QDir(sub).filePath(symbolFileStem(symbol.name) + QStringLiteral(".vkd"));
    Document doc;
    BlockDef* def = doc.createBlock(block.name, block.basePoint);
    def->entities = std::move(block.entities);
    def->meta = block.meta;
    QString saveError;
    if (!NativeStore::save(doc, path, saveError)) {
        *error = QStringLiteral("cannot write '%1': %2").arg(path, saveError);
        return false;
    }
    std::unique_ptr<Document> back = NativeStore::load(path, saveError);
    const BlockDef* reread = back ? back->blockByName(symbol.name) : nullptr;
    if (!reread) {
        *error = QStringLiteral("'%1' does not read back with a block '%2' (%3)")
                     .arg(path, symbol.name, saveError);
        return false;
    }
    NativeSymbol check;
    const SymbolBridgeResult back2 = symbolFromBlock(*reread, check);
    if (!back2.ok) {
        *error = QStringLiteral("'%1': %2").arg(path, back2.error);
        return false;
    }
    const QString before = nativePinTableDigest(symbol.pins);
    const QString after = nativePinTableDigest(check.pins);
    if (before != after) {
        *error = QStringLiteral("'%1' does not carry the same %2 pin(s) after the write (%3 vs %4)")
                     .arg(path)
                     .arg(symbol.pins.size())
                     .arg(before.left(12), after.left(12));
        return false;
    }
    if (out) {
        out->path = path;
        out->name = symbol.name;
        out->entities = int(reread->entities.size());
        out->pins = int(check.pins.size());
        out->pinDigest = after;
    }
    return true;
}

QJsonObject footprintIndexEntry(const QString& file, const QString& statedFile,
                                const QString& name, const QString& symbolName,
                                const QString& model3dName, QString* error)
{
    QString loadError;
    std::unique_ptr<Document> doc = NativeStore::load(file, loadError);
    if (!doc) {
        if (error)
            *error = QStringLiteral("'%1': %2").arg(file, loadError);
        return {};
    }
    const BlockDef* block = doc->blockByName(name);
    if (!block) {
        if (error)
            *error = QStringLiteral("'%1' holds no block '%2'").arg(file, name);
        return {};
    }
    pcb::FootprintEntry meta;
    QString metaError;
    if (!pcb::footprintMeta(block->meta, meta, &metaError)) {
        if (error)
            *error = QStringLiteral("'%1': %2").arg(file, metaError);
        return {};
    }
    const std::vector<pcb::FootprintPad> pads = pcb::readBlockPads(*block);

    QJsonArray padArray;
    for (const pcb::FootprintPad& p : pads) {
        padArray.append(QJsonObject{
            {QStringLiteral("designator"), p.designator},
            {QStringLiteral("centre"), QJsonArray{round6(p.centre.x), round6(p.centre.y)}},
            {QStringLiteral("size"), QJsonArray{round6(p.size.w), round6(p.size.h)}},
            {QStringLiteral("shape"), pcb::padShapeToken(p.shape)},
            {QStringLiteral("layer"), p.layer},
            {QStringLiteral("hole"), round6(p.holeMm)},
        });
    }
    QJsonArray tagArray;
    for (const QString& t : meta.tags)
        tagArray.append(t);

    // Is the file the model names actually beside the document? (The reference
    // is relative to the `.vkd`, exactly as a block reads it.)
    bool modelPresent = false;
    if (meta.model.stated()) {
        pcb::FootprintEntry withFile = meta;
        withFile.file = file;
        QString resolved;
        modelPresent = pcb::resolveFootprintModel(withFile, resolved, nullptr)
                    && QFileInfo::exists(resolved);
    }

    QJsonObject entry{
        {QStringLiteral("name"), name},
        {QStringLiteral("file"), statedFile},
        {QStringLiteral("description"), meta.description},
        {QStringLiteral("prefix"), meta.prefix},
        {QStringLiteral("height_mm"), meta.heightMm},
        {QStringLiteral("courtyard"),
         QJsonObject{{QStringLiteral("w"), meta.courtyardW},
                     {QStringLiteral("h"), meta.courtyardH},
                     // LIB-10: WHERE the rectangle was read. The Altium format
                     // states no courtyard field, so the layer is a vendor
                     // convention and the index must carry it too — FOOTLIB
                     // answers from here, not from the block. Empty = the block
                     // states none (a `.vkd` written before this card).
                     {QStringLiteral("layer"), meta.courtyardLayer},
                     {QStringLiteral("rejected_layer"), meta.courtyardRejectedLayer}}},
        {QStringLiteral("reference_layer"), meta.referenceLayer},
        {QStringLiteral("symbol"), symbolName},
        {QStringLiteral("model3d"), model3dName},
        {QStringLiteral("model"),
         meta.model.stated() ? pcb::footprintModelMeta(meta.model) : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("model_present"), modelPresent},
        {QStringLiteral("tags"), tagArray},
        {QStringLiteral("pads"), padArray},
    };
    if (meta.courtyardOrigin) {
        QJsonObject courtyard = entry.value(QStringLiteral("courtyard")).toObject();
        courtyard[QStringLiteral("x")] = meta.courtyardX;
        courtyard[QStringLiteral("y")] = meta.courtyardY;
        entry[QStringLiteral("courtyard")] = courtyard;
    }
    return entry;
}

QJsonObject symbolIndexEntry(const QString& file, const QString& statedFile,
                             const NativeSymbol& symbol, const QString& footprintName,
                             QString* error)
{
    QString loadError;
    std::unique_ptr<Document> doc = NativeStore::load(file, loadError);
    if (!doc) {
        if (error)
            *error = QStringLiteral("'%1': %2").arg(file, loadError);
        return {};
    }
    const BlockDef* block = doc->blockByName(symbol.name);
    if (!block) {
        if (error)
            *error = QStringLiteral("'%1' holds no block '%2'").arg(file, symbol.name);
        return {};
    }
    // The trio link lives in the BLOCK (its FOOTPRINT attdef); the index states
    // what the block says, and `footprintName` is only the fallback for a
    // symbol whose source stated none.
    QString link = symbol.footprint.trimmed();
    if (link.isEmpty())
        link = footprintName;
    QJsonObject entry{
        {QStringLiteral("name"), symbol.name},
        {QStringLiteral("file"), statedFile},
        {QStringLiteral("description"), symbol.description},
        {QStringLiteral("prefix"), prefixOfDesignator(symbol.designator)},
        {QStringLiteral("value"), symbol.value},
        {QStringLiteral("footprint"), link},
        {QStringLiteral("tags"), QJsonArray{}},
    };
    return entry;
}

bool mergeLibraryIndex(const QString& folder, const QJsonObject& footprintEntry,
                       const QJsonObject& symbolEntry, const QJsonObject& trioEntry,
                       QString* error)
{
    if (!QDir().mkpath(folder)) {
        *error = QStringLiteral("cannot create the folder '%1'").arg(folder);
        return false;
    }
    const QString indexPath = QDir(folder).filePath(QStringLiteral("index.json"));
    QString parseError;
    QJsonObject index = readJsonObject(indexPath, &parseError);
    if (!parseError.isEmpty()) {
        // A corrupt index is REFUSED, never overwritten: it may be the only
        // statement of the components already in this folder.
        *error = QStringLiteral("the library index cannot be merged: %1").arg(parseError);
        return false;
    }

    const auto mergeInto = [](QJsonObject& root, const char* key, const QJsonObject& entry,
                              const char* nameKey) {
        QJsonArray array = root.value(QLatin1String(key)).toArray();
        QJsonArray kept;
        const QString name = entry.value(QLatin1String(nameKey)).toString();
        for (const QJsonValue& v : array) {
            if (v.toObject().value(QLatin1String(nameKey)).toString() == name)
                continue;
            kept.append(v);
        }
        kept.append(entry);
        std::vector<QJsonObject> sorted;
        sorted.reserve(size_t(kept.size()));
        for (const QJsonValue& v : kept)
            sorted.push_back(v.toObject());
        std::sort(sorted.begin(), sorted.end(), [nameKey](const QJsonObject& a,
                                                          const QJsonObject& b) {
            return a.value(QLatin1String(nameKey)).toString()
                 < b.value(QLatin1String(nameKey)).toString();
        });
        QJsonArray out;
        for (const QJsonObject& o : sorted)
            out.append(o);
        root[QLatin1String(key)] = out;
    };

    if (!footprintEntry.isEmpty())
        mergeInto(index, "footprints", footprintEntry, "name");
    if (!symbolEntry.isEmpty())
        mergeInto(index, "symbols", symbolEntry, "name");
    if (!trioEntry.isEmpty()) {
        QJsonArray trio = index.value(QStringLiteral("trio")).toArray();
        QJsonArray kept;
        const QString component = trioEntry.value(QStringLiteral("component")).toString();
        for (const QJsonValue& v : trio) {
            if (v.toObject().value(QStringLiteral("component")).toString() == component)
                continue;
            kept.append(v);
        }
        kept.append(trioEntry);
        std::vector<QJsonObject> sorted;
        sorted.reserve(size_t(kept.size()));
        for (const QJsonValue& v : kept)
            sorted.push_back(v.toObject());
        std::sort(sorted.begin(), sorted.end(), [](const QJsonObject& a, const QJsonObject& b) {
            return a.value(QStringLiteral("component")).toString()
                 < b.value(QStringLiteral("component")).toString();
        });
        QJsonArray out;
        for (const QJsonObject& o : sorted)
            out.append(o);
        index[QStringLiteral("trio")] = out;
    }

    index.insert(QStringLiteral("version"), 1);
    index.insert(QStringLiteral("units"), QStringLiteral("mm"));
    if (!index.contains(QStringLiteral("generator"))) {
        index.insert(QStringLiteral("generator"),
                     QStringLiteral("IMPORTLIB (io/ComponentLibrary) — each entry read back from "
                                    "its own .vkd"));
    }
    index.insert(QStringLiteral("note"),
                 QStringLiteral("Each entry is read back from its own .vkd: the document is the "
                                "source of truth, this file is derived from it. Merged by "
                                "IMPORTLIB; components already here were kept."));

    QFile f(indexPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        *error = QStringLiteral("cannot write '%1': %2").arg(indexPath, f.errorString());
        return false;
    }
    f.write(QJsonDocument(index).toJson(QJsonDocument::Indented));
    f.close();
    return true;
}

} // namespace io
} // namespace viki
