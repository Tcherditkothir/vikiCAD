#include "io/LibraryIndex.h"

#include <QFileInfo>
#include <QJsonArray>

#include <algorithm>

#include "pcb/Footprint3d.h"

// See io/LibraryIndex.h for the contract. This file is deliberately free of
// QtWidgets and of CommandProcessor: the model is a pure snapshot of the two
// library scanners, so the GUI panel can only ever render what a Catch2 test
// can inspect.
namespace viki {
namespace io {
namespace {

QString lower(const QString& s) { return s.trimmed().toLower(); }

bool sameName(const QString& a, const QString& b)
{
    return lower(a) == lower(b);
}

void fillSymbolDetails(LibraryRow& row, const sch::SymbolEntry& e)
{
    row.name = e.name;
    row.description = e.description;
    row.prefix = e.prefix;
    row.value = e.value;
    row.footprint = e.footprint;
    // The pin count lives in the .vkd, never in index.json (the .vkd is the
    // source of truth). A library entry with no readable file keeps 0: the
    // panel then says "pins ?" instead of inventing a pin table.
    if (!e.file.isEmpty() && QFileInfo::exists(e.file)) {
        const sch::SymbolDefinition def = sch::loadSymbol(e);
        if (def.ok)
            row.pins = int(def.pins.size());
    }
}

void fillFootprintDetails(LibraryRow& row, const pcb::FootprintEntry& e)
{
    row.name = e.name;
    row.description = e.description;
    row.prefix = e.prefix;
    row.heightMm = e.heightMm;
    row.symbol = e.symbol;
    row.model3d = e.model3d;
    if (!e.file.isEmpty() && QFileInfo::exists(e.file)) {
        const pcb::FootprintDefinition def = pcb::loadFootprint(e);
        if (def.ok)
            row.pads = int(def.pads.size());
    }
    QString resolved;
    row.modelPresent = e.model.stated() && pcb::resolveFootprintModel(e, resolved, nullptr)
                       && QFileInfo::exists(resolved);
}

TrioLeg leg(LibraryKind kind, const QString& name, bool present, const QString& detail)
{
    TrioLeg out;
    out.kind = kind;
    out.name = name;
    out.present = present;
    out.detail = detail;
    return out;
}

QString pinText(const LibraryRow& r)
{
    return r.pins > 0 ? QStringLiteral("pins %1").arg(r.pins) : QStringLiteral("pins unknown");
}

QString padText(const LibraryRow& r)
{
    return r.pads > 0 ? QStringLiteral("pads %1").arg(r.pads) : QStringLiteral("pads unknown");
}

QString heightText(const LibraryRow& r)
{
    return r.heightMm > 0.0 ? QStringLiteral("height %1 mm").arg(r.heightMm)
                            : QStringLiteral("height unknown");
}

const LibraryRow* findRow(const QVector<LibraryRow>& rows, const QString& name)
{
    for (const LibraryRow& r : rows)
        if (sameName(r.name, name))
            return &r;
    return nullptr;
}

} // namespace

QString libraryKindName(LibraryKind kind)
{
    switch (kind) {
    case LibraryKind::Symbol:
        return QStringLiteral("symbol");
    case LibraryKind::Footprint:
        return QStringLiteral("footprint");
    case LibraryKind::Model3d:
        return QStringLiteral("model3d");
    }
    return QStringLiteral("unknown");
}

LibraryIndexModel buildLibraryIndex(const sch::SymbolLibrary& syms,
                                    const pcb::FootprintLibrary& fps)
{
    LibraryIndexModel out;
    out.symbolRoots = syms.roots;
    out.footprintRoots = fps.roots;
    out.warnings = syms.warnings;
    out.warnings.append(fps.warnings);

    out.symbols.reserve(syms.entries.size());
    for (const sch::SymbolEntry& e : syms.entries) {
        LibraryRow row;
        row.kind = LibraryKind::Symbol;
        fillSymbolDetails(row, e);
        out.symbols.push_back(std::move(row));
    }
    out.footprints.reserve(fps.entries.size());
    for (const pcb::FootprintEntry& e : fps.entries) {
        LibraryRow row;
        row.kind = LibraryKind::Footprint;
        fillFootprintDetails(row, e);
        out.footprints.push_back(std::move(row));
    }
    std::sort(out.symbols.begin(), out.symbols.end(),
              [](const LibraryRow& a, const LibraryRow& b) { return a.name < b.name; });
    std::sort(out.footprints.begin(), out.footprints.end(),
              [](const LibraryRow& a, const LibraryRow& b) { return a.name < b.name; });
    return out;
}

LibraryIndexModel scanLibraryIndex()
{
    return buildLibraryIndex(sch::scanSymbolLibrary(), pcb::scanFootprintLibrary());
}

QVector<LibraryRow> LibraryIndexModel::filtered(const QString& text) const
{
    const QString needle = lower(text);
    QVector<LibraryRow> out;
    const auto matches = [&needle](const LibraryRow& r) {
        if (needle.isEmpty())
            return true;
        return lower(r.name).contains(needle) || lower(r.description).contains(needle)
               || lower(r.prefix).contains(needle) || lower(r.value).contains(needle);
    };
    for (const LibraryRow& r : symbols)
        if (matches(r))
            out.push_back(r);
    for (const LibraryRow& r : footprints)
        if (matches(r))
            out.push_back(r);
    return out;
}

Trio LibraryIndexModel::trio(const QString& kindName, const QString& name) const
{
    Trio out;
    out.selectedKind = kindName;
    out.selectedName = name;

    // A model row is only reachable THROUGH a footprint: use the footprint that
    // states it, so the same resolution serves all three tree halves.
    if (kindName == libraryKindName(LibraryKind::Model3d)) {
        for (const LibraryRow& f : footprints) {
            if (!sameName(f.model3d, name))
                continue;
            return trio(libraryKindName(LibraryKind::Footprint), f.name);
        }
        out.missing << QStringLiteral("no footprint mentions model '%1'").arg(name);
        return out;
    }

    const bool isSymbol = kindName == libraryKindName(LibraryKind::Symbol);
    const QVector<LibraryRow>& own = isSymbol ? symbols : footprints;
    const LibraryRow* selected = findRow(own, name);
    if (!selected) {
        out.missing << QStringLiteral("no %1 '%2' in the library").arg(kindName, name);
        return out;
    }
    const LibraryRow& row = *selected;

    if (isSymbol) {
        out.legs.push_back(leg(LibraryKind::Symbol, row.name, true,
                               QStringLiteral("%1 · %2 · %3")
                                   .arg(pinText(row), row.prefix,
                                        row.value.isEmpty() ? QStringLiteral("value unknown")
                                                            : row.value)));
        QString fpName = row.footprint;
        if (fpName.isEmpty()) {
            // The symbol states no link: find the footprint that names IT (the
            // shipped R_0603 states symbol=R while R states no footprint).
            for (const LibraryRow& f : footprints) {
                if (sameName(f.symbol, row.name)) {
                    fpName = f.name;
                    break;
                }
            }
        }
        const LibraryRow* fp = findRow(footprints, fpName);
        if (!fp) {
            out.legs.push_back(leg(LibraryKind::Footprint, fpName, false,
                                   fpName.isEmpty() ? QStringLiteral("no footprint link stated")
                                                    : QStringLiteral("footprint absent")));
            out.missing << (fpName.isEmpty()
                                ? QStringLiteral("symbol '%1' states no footprint").arg(row.name)
                                : QStringLiteral("no footprint '%1'").arg(fpName));
        } else {
            out.legs.push_back(leg(LibraryKind::Footprint, fp->name, true,
                                   QStringLiteral("%1 · %2")
                                       .arg(padText(*fp), heightText(*fp))));
            const QString modelName = fp->model3d;
            out.legs.push_back(leg(LibraryKind::Model3d, modelName, fp->modelPresent,
                                   fp->modelPresent ? QStringLiteral("file present")
                                                    : QStringLiteral("file missing")));
            if (modelName.isEmpty())
                out.missing << QStringLiteral("footprint '%1' states no 3D model").arg(fp->name);
            else if (!fp->modelPresent)
                out.missing << QStringLiteral("3D model '%1' file missing").arg(modelName);
        }
        return out;
    }

    // A footprint row: its own leg first, then its declared symbol and model.
    out.legs.push_back(leg(LibraryKind::Footprint, row.name, true,
                           QStringLiteral("%1 · %2").arg(padText(row), heightText(row))));
    const LibraryRow* sym = findRow(symbols, row.symbol);
    if (!sym) {
        out.legs.push_back(leg(LibraryKind::Symbol, row.symbol, false,
                               row.symbol.isEmpty() ? QStringLiteral("no symbol link stated")
                                                    : QStringLiteral("symbol absent")));
        out.missing << (row.symbol.isEmpty()
                            ? QStringLiteral("footprint '%1' states no symbol").arg(row.name)
                            : QStringLiteral("no symbol '%1'").arg(row.symbol));
    } else {
        out.legs.push_back(leg(LibraryKind::Symbol, sym->name, true,
                               QStringLiteral("%1 · %2 · %3")
                                   .arg(pinText(*sym), sym->prefix,
                                        sym->value.isEmpty() ? QStringLiteral("value unknown")
                                                             : sym->value)));
    }
    out.legs.push_back(leg(LibraryKind::Model3d, row.model3d, row.modelPresent,
                           row.modelPresent ? QStringLiteral("file present")
                                            : QStringLiteral("file missing")));
    if (row.model3d.isEmpty())
        out.missing << QStringLiteral("footprint '%1' states no 3D model").arg(row.name);
    else if (!row.modelPresent)
        out.missing << QStringLiteral("3D model '%1' file missing").arg(row.model3d);
    return out;
}

QJsonObject LibraryIndexModel::stateJson(const QString& filter, const QString& selectedKind,
                                         const QString& selectedName) const
{
    const QVector<LibraryRow> rows = filtered(filter);
    QJsonArray symbolArray, footprintArray, visibleArray, modelArray;
    for (const LibraryRow& r : symbols)
        symbolArray.append(r.name);
    for (const LibraryRow& r : footprints) {
        footprintArray.append(r.name);
        if (!r.model3d.isEmpty())
            modelArray.append(r.model3d);
    }
    for (const LibraryRow& r : rows) {
        visibleArray.append(QJsonObject{
            {QStringLiteral("kind"), libraryKindName(r.kind)},
            {QStringLiteral("name"), r.name},
        });
    }
    const Trio t = trio(selectedKind, selectedName);
    QJsonArray legs;
    for (const TrioLeg& l : t.legs) {
        legs.append(QJsonObject{
            {QStringLiteral("kind"), libraryKindName(l.kind)},
            {QStringLiteral("name"), l.name},
            {QStringLiteral("present"), l.present},
            {QStringLiteral("detail"), l.detail},
        });
    }
    QJsonArray missing;
    for (const QString& m : t.missing)
        missing.append(m);
    QJsonArray warningArray;
    for (const QString& w : this->warnings)
        warningArray.append(w);

    return QJsonObject{
        {QStringLiteral("count"), count()},
        {QStringLiteral("symbols"), symbolArray},
        {QStringLiteral("footprints"), footprintArray},
        {QStringLiteral("models"), modelArray},
        {QStringLiteral("visible"), visibleArray},
        {QStringLiteral("filter"), filter},
        {QStringLiteral("selected"),
         QJsonObject{{QStringLiteral("kind"), selectedKind},
                     {QStringLiteral("name"), selectedName}}},
        {QStringLiteral("trio"),
         QJsonObject{{QStringLiteral("legs"), legs},
                     {QStringLiteral("missing"), missing},
                     {QStringLiteral("complete"), t.complete()}}},
        {QStringLiteral("warnings"), warningArray},
    };
}

} // namespace io
} // namespace viki
