#include "sch/SymbolLib.h"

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

namespace viki {
namespace sch {
namespace {

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

QString upper(const QString& s)
{
    return s.trimmed().toUpper();
}

// DESIGNATOR / VALUE defaults of a block: they live in its AttDef entities, so
// a library file declares its own prefix and default value without any extra
// metadata format.
QString attDefDefault(const BlockDef& def, const QString& tag)
{
    for (const auto& e : def.entities)
        if (const auto* ad = dynamic_cast<const AttDefEntity*>(e.get()))
            if (ad->tag().compare(tag, Qt::CaseInsensitive) == 0)
                return ad->defaultValue();
    return {};
}

QString prefixFromDesignator(const QString& designator)
{
    QString p;
    for (const QChar c : designator) {
        if (c.isLetter())
            p += c;
        else
            break;
    }
    return p.isEmpty() ? QStringLiteral("U") : p;
}

struct MirrorScale {
    double sx = 1.0;
    double sy = 0.0; // 0 = "same as sx" in InsertEntity
};

MirrorScale mirrorScale(const QString& mirror)
{
    const QString m = upper(mirror);
    if (m.isEmpty() || m == QLatin1String("NONE"))
        return {1.0, 0.0};
    if (m == QLatin1String("X"))
        return {1.0, -1.0}; // flip about the X axis
    if (m == QLatin1String("Y"))
        return {-1.0, 1.0}; // flip about the Y axis (scale_y must be explicit,
                            // 0 would mean "uniform", i.e. a 180° turn)
    if (m == QLatin1String("BOTH") || m == QLatin1String("XY"))
        return {-1.0, -1.0};
    return {1.0, 0.0};
}

} // namespace

// --------------------------------------------------------------- pin roles

QString pinRoleName(PinRole role)
{
    switch (role) {
    case PinRole::Input:
        return QStringLiteral("input");
    case PinRole::Output:
        return QStringLiteral("output");
    case PinRole::Bidir:
        return QStringLiteral("bidir");
    case PinRole::TriState:
        return QStringLiteral("tristate");
    case PinRole::Passive:
        return QStringLiteral("passive");
    case PinRole::Power:
        return QStringLiteral("power");
    case PinRole::OpenCollector:
        return QStringLiteral("open_collector");
    case PinRole::OpenEmitter:
        return QStringLiteral("open_emitter");
    }
    return QStringLiteral("passive");
}

bool pinRoleFromName(const QString& name, PinRole* out)
{
    const QString n = upper(name);
    if (n == QLatin1String("INPUT") || n == QLatin1String("IN"))
        *out = PinRole::Input;
    else if (n == QLatin1String("OUTPUT") || n == QLatin1String("OUT"))
        *out = PinRole::Output;
    else if (n == QLatin1String("BIDIR") || n == QLatin1String("BIDIRECTIONAL"))
        *out = PinRole::Bidir;
    else if (n == QLatin1String("TRISTATE") || n == QLatin1String("TRI-STATE"))
        *out = PinRole::TriState;
    else if (n == QLatin1String("PASSIVE"))
        *out = PinRole::Passive;
    else if (n == QLatin1String("POWER") || n == QLatin1String("PWR"))
        *out = PinRole::Power;
    else if (n == QLatin1String("OPEN_COLLECTOR") || n == QLatin1String("OPENCOLLECTOR"))
        *out = PinRole::OpenCollector;
    else if (n == QLatin1String("OPEN_EMITTER") || n == QLatin1String("OPENEMITTER"))
        *out = PinRole::OpenEmitter;
    else
        return false;
    return true;
}

Vec2d SymbolPin::tip() const
{
    const double r = direction * M_PI / 180.0;
    return location + Vec2d{std::cos(r), std::sin(r)} * length;
}

// ----------------------------------------------------------------- library

QStringList symbolRoots()
{
    QStringList roots;
    const auto add = [&roots](const QString& dir) {
        if (dir.isEmpty())
            return;
        const QString clean = QDir(dir).absolutePath();
        if (!roots.contains(clean))
            roots.push_back(clean);
    };

    const QByteArray env = qgetenv("VIKICAD_SYMBOLS");
    if (!env.isEmpty())
        for (const QString& part : QString::fromLocal8Bit(env).split(QLatin1Char(':'),
                                                                      Qt::SkipEmptyParts))
            add(part);

    if (QCoreApplication::instance()) {
        const QString appDir = QCoreApplication::applicationDirPath();
        // Install layout: <prefix>/bin/../share/vikicad/symbols.
        add(appDir + QStringLiteral("/../share/vikicad/symbols"));
        // Build layout: build/debug/cli → repository root/share/symbols.
        add(appDir + QStringLiteral("/../../../share/symbols"));
    }
#ifdef VIKICAD_SYMBOL_DIR
    add(QString::fromUtf8(VIKICAD_SYMBOL_DIR));
#endif
    add(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
        + QStringLiteral("/vikicad/symbols"));
    return roots;
}

std::vector<SymbolPin> readBlockPins(const BlockDef& def)
{
    std::vector<SymbolPin> pins;
    for (const auto& e : def.entities) {
        const auto* poly = dynamic_cast<const PolylineEntity*>(e.get());
        if (!poly || poly->vertices().size() < 2)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("sch.role")).toString() != QLatin1String("pin"))
            continue;
        SymbolPin pin;
        pin.number = x.value(QStringLiteral("sch.pinnumber")).toString();
        pin.name = x.value(QStringLiteral("sch.pinname")).toString();
        if (!pinRoleFromName(x.value(QStringLiteral("sch.elec")).toString(), &pin.role))
            pin.role = PinRole::Passive;
        pin.location = poly->vertices().front().pos;
        const Vec2d tip = poly->vertices().back().pos;
        // The stored direction/length are the contract; the drawn segment is the
        // geometry. When a hand-made block omits them, derive them from the
        // segment so the data and the drawing never disagree.
        const QJsonValue dirValue = x.value(QStringLiteral("sch.pindir"));
        const QJsonValue lenValue = x.value(QStringLiteral("sch.pinlen"));
        const bool haveDir = dirValue.isDouble();
        const bool haveLen = lenValue.isDouble();
        pin.direction = haveDir ? dirValue.toDouble() : 0.0;
        pin.length = haveLen ? lenValue.toDouble() : 0.0;
        if (!haveDir || !haveLen) {
            const Vec2d d = tip - pin.location;
            if (!haveDir)
                pin.direction = std::atan2(d.y, d.x) * 180.0 / M_PI;
            if (!haveLen)
                pin.length = std::hypot(d.x, d.y);
        }
        pins.push_back(std::move(pin));
    }
    // Pin order is the file order; sort by number for a stable report while
    // keeping non-numeric numbers ("GND") after the numeric ones.
    std::stable_sort(pins.begin(), pins.end(), [](const SymbolPin& a, const SymbolPin& b) {
        bool oka = false, okb = false;
        const int na = a.number.toInt(&oka);
        const int nb = b.number.toInt(&okb);
        if (oka && okb)
            return na < nb;
        if (oka != okb)
            return oka;
        return a.number < b.number;
    });
    return pins;
}

SymbolLibrary scanSymbolLibrary(const QStringList& roots)
{
    SymbolLibrary lib;
    lib.roots = roots.isEmpty() ? symbolRoots() : roots;

    std::map<QString, QString> seen; // name -> file that provided it
    for (const QString& root : lib.roots) {
        const QDir dir(root);
        if (!dir.exists())
            continue;

        std::vector<SymbolEntry> fromRoot;
        // 1. index.json — metadata + explicit file mapping.
        QFile indexFile(dir.filePath(QStringLiteral("index.json")));
        if (indexFile.open(QIODevice::ReadOnly)) {
            QJsonParseError err{};
            const QJsonDocument jd = QJsonDocument::fromJson(indexFile.readAll(), &err);
            indexFile.close();
            if (err.error != QJsonParseError::NoError) {
                lib.warnings.append(QStringLiteral("%1/index.json: %2").arg(root, err.errorString()));
            } else {
                const QJsonArray arr = jd.object().value(QStringLiteral("symbols")).toArray();
                for (const QJsonValue& v : arr) {
                    const QJsonObject o = v.toObject();
                    SymbolEntry e;
                    e.name = o.value(QStringLiteral("name")).toString();
                    if (e.name.isEmpty())
                        continue;
                    e.file = o.value(QStringLiteral("file")).toString();
                    e.description = o.value(QStringLiteral("description")).toString();
                    e.prefix = o.value(QStringLiteral("prefix")).toString(QStringLiteral("U"));
                    e.value = o.value(QStringLiteral("value")).toString();
                    e.footprint = o.value(QStringLiteral("footprint")).toString();
                    for (const QJsonValue& t : o.value(QStringLiteral("tags")).toArray())
                        e.tags << t.toString();
                    if (!e.file.isEmpty() && !QFileInfo(e.file).isAbsolute())
                        e.file = dir.filePath(e.file);
                    if (e.file.isEmpty() || !QFileInfo::exists(e.file)) {
                        lib.warnings.append(QStringLiteral("symbol '%1': file '%2' is missing in %3")
                                                .arg(e.name, e.file, root));
                        continue;
                    }
                    fromRoot.push_back(std::move(e));
                }
            }
        }

        // 2. Every *.vkd of the folder, for whatever the index does not name —
        //    a symbol dropped in by hand is still usable, the index is not a lock.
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
                                [&def, &file](const SymbolEntry& e) {
                                    return e.name == def->name && e.file == file;
                                }))
                    continue;
                SymbolEntry e;
                e.name = def->name;
                e.file = file;
                e.prefix = prefixFromDesignator(attDefDefault(*def, QStringLiteral("DESIGNATOR")));
                e.value = attDefDefault(*def, QStringLiteral("VALUE"));
                // The trio link lives in the block, not in the index: a symbol
                // dropped into the folder by hand still knows its footprint.
                e.footprint = attDefDefault(*def, QStringLiteral("FOOTPRINT"));
                fromRoot.push_back(std::move(e));
            }
        }

        for (SymbolEntry& e : fromRoot) {
            const auto it = seen.find(e.name);
            if (it != seen.end()) {
                lib.warnings.append(QStringLiteral("symbol '%1' shadowed: %2 wins over %3")
                                        .arg(e.name, it->second, e.file));
                continue;
            }
            // The index is metadata and an accelerator, and an index written
            // before the trio field existed states no footprint: read the block
            // rather than publish an empty link for a symbol that has one.
            if (e.footprint.isEmpty()) {
                QString readError;
                if (std::unique_ptr<Document> doc = NativeStore::load(e.file, readError)) {
                    if (const BlockDef* def = doc->blockByName(e.name))
                        e.footprint = attDefDefault(*def, QStringLiteral("FOOTPRINT"));
                }
            }
            seen.emplace(e.name, e.file);
            if (e.description.isEmpty())
                e.description = QFileInfo(e.file).fileName();
            lib.entries.push_back(std::move(e));
        }
    }

    std::sort(lib.entries.begin(), lib.entries.end(),
              [](const SymbolEntry& a, const SymbolEntry& b) { return a.name < b.name; });
    return lib;
}

const SymbolEntry* findSymbol(const SymbolLibrary& lib, const QString& name)
{
    for (const SymbolEntry& e : lib.entries)
        if (e.name.compare(name, Qt::CaseInsensitive) == 0)
            return &e;
    return nullptr;
}

SymbolDefinition loadSymbol(const SymbolEntry& entry)
{
    SymbolDefinition def;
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
    def.pins = readBlockPins(*block);
    def.ok = true;
    return def;
}

// ---------------------------------------------------------------- insertion

Xform2d placementXform(const SymbolPlacement& pl, const Vec2d& base)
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

QString nextDesignator(const Document& doc, const QString& prefix)
{
    const QString p = prefix.isEmpty() ? QStringLiteral("U") : prefix;
    QRegularExpression re(QStringLiteral("^%1(\\d+)$").arg(QRegularExpression::escape(p)),
                          QRegularExpression::CaseInsensitiveOption);
    int maxN = 0;
    for (const EntityId id : doc.drawOrder()) {
        const auto* ins = dynamic_cast<const InsertEntity*>(doc.entity(id));
        if (!ins)
            continue;
        const QString d = ins->attributes.value(QStringLiteral("DESIGNATOR")).toString();
        const auto m = re.match(d.trimmed());
        if (m.hasMatch())
            maxN = std::max(maxN, m.captured(1).toInt());
    }
    return p + QString::number(maxN + 1);
}

SymbolInsertResult insertSymbol(Document& doc, const SymbolPlacement& pl)
{
    SymbolInsertResult res;
    const SymbolLibrary lib = scanSymbolLibrary();
    const SymbolEntry* entry = findSymbol(lib, pl.name);
    if (!entry) {
        QStringList names;
        for (const SymbolEntry& e : lib.entries)
            names << e.name;
        res.error = QStringLiteral("no symbol '%1' in the library (%2) — %3")
                        .arg(pl.name,
                             names.isEmpty() ? QStringLiteral("empty")
                                             : names.join(QLatin1Char(' ')),
                             lib.roots.isEmpty() ? QStringLiteral("no library folder is configured")
                                                 : lib.roots.join(QLatin1Char(':')));
        return res;
    }
    const SymbolDefinition def = loadSymbol(*entry);
    if (!def.ok) {
        res.error = def.error;
        return res;
    }

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("SYMBOL"));

    BlockDef* target = doc.blockByName(entry->name);
    if (!target) {
        target = doc.createBlock(entry->name, def.basePoint);
        for (const auto& e : def.document->blockByName(entry->name)->entities)
            target->entities.push_back(e->clone());
    }

    const MirrorScale s = mirrorScale(pl.mirror);
    auto insert = std::make_unique<InsertEntity>();
    insert->blockName = entry->name;
    insert->position = pl.position;
    insert->rotation = pl.rotationDeg * M_PI / 180.0;
    insert->scale = s.sx;
    insert->scaleY = s.sy;
    insert->attributes[QStringLiteral("DESIGNATOR")] =
        pl.designator.isEmpty() ? nextDesignator(doc, entry->prefix) : upper(pl.designator);
    insert->attributes[QStringLiteral("VALUE")] =
        pl.value.isEmpty() ? entry->value : pl.value;
    insert->attributes[QStringLiteral("FOOTPRINT")] = QString();
    res.designator = insert->attributes.value(QStringLiteral("DESIGNATOR")).toString();
    res.value = insert->attributes.value(QStringLiteral("VALUE")).toString();
    res.blockName = entry->name;
    res.insertId = doc.addEntity(std::move(insert));

    if (ownedTx)
        doc.commitTransaction();

    const Xform2d xf = placementXform(pl, def.basePoint);
    for (const SymbolPin& p : def.pins) {
        SymbolPin abs = p;
        abs.location = xf.apply(p.location);
        const double dir = p.direction * M_PI / 180.0;
        const Vec2d tip = p.location + Vec2d{std::cos(dir), std::sin(dir)} * p.length;
        const Vec2d absTip = xf.apply(tip);
        abs.direction = std::atan2(absTip.y - abs.location.y, absTip.x - abs.location.x)
                        * 180.0 / M_PI;
        abs.length = std::hypot(absTip.x - abs.location.x, absTip.y - abs.location.y);
        res.pins.push_back(std::move(abs));
    }
    res.ok = true;
    return res;
}

// -------------------------------------------------------------- text views

QString symbolListText(const SymbolLibrary& lib)
{
    QStringList out;
    out << QStringLiteral("symbol library: roots=%1 symbols=%2")
               .arg(lib.roots.size())
               .arg(lib.entries.size());
    for (const QString& r : lib.roots)
        out << QStringLiteral("root %1").arg(r);
    for (const SymbolEntry& e : lib.entries) {
        out << QStringLiteral("symbol %1 prefix=%2 value=\"%3\": %4 (%5)")
                   .arg(e.name.leftJustified(10), e.prefix, e.value, e.description,
                        QFileInfo(e.file).fileName());
    }
    for (const QString& w : lib.warnings)
        out << QStringLiteral("warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

QString symbolInfoText(const SymbolDefinition& def)
{
    if (!def.ok)
        return QStringLiteral("symbol: %1").arg(def.error);
    QStringList out;
    out << QStringLiteral("symbol %1 — %2").arg(def.entry.name, def.entry.description);
    out << QStringLiteral("file: %1 base=%2 pins=%3 prefix=%4 value=\"%5\"")
               .arg(def.entry.file, coord(def.basePoint))
               .arg(def.pins.size())
               .arg(def.entry.prefix, def.entry.value);
    // THE TRIO LINK, printed where a human looks for it: the symbol names the
    // footprint it belongs with, by the name the footprint library answers to.
    out << (def.entry.footprint.isEmpty()
                ? QStringLiteral("trio: no footprint named (the block states no FOOTPRINT "
                                 "AttDef)")
                : QStringLiteral("trio: footprint \"%1\"").arg(def.entry.footprint));
    for (const SymbolPin& p : def.pins)
        out << QStringLiteral("  pin %1 name=\"%2\" role=%3 loc=%4 dir=%5 len=%6 tip=%7")
                   .arg(p.number, p.name, pinRoleName(p.role), coord(p.location))
                   .arg(p.direction, 0, 'f', 1)
                   .arg(p.length, 0, 'f', 3)
                   .arg(coord(p.tip()));
    if (def.pins.empty())
        out << QStringLiteral("  (no pin — this block carries no sch.role=\"pin\" entity)");
    return out.join(QLatin1Char('\n'));
}

} // namespace sch
} // namespace viki
