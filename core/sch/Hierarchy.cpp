#include "sch/Hierarchy.h"

#include <algorithm>
#include <deque>
#include <map>

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include "doc/Annotations.h"
#include "doc/EntitiesEx.h"
#include "io/FileOpen.h"
#include "sch/Geometry.h"
#include "sch/Wiring.h"

namespace viki {
namespace sch {
namespace {

// Sheet instances are laid side by side this far apart so that no two sheets
// can ever share a point by accident. One sheet is a few hundred millimetres
// wide; 1e6 mm is three orders of magnitude of headroom, and doubles still hold
// a millimetre to 1e-8 there — far below the netlist's 1e-6 coincidence test.
constexpr double kSheetSpacing = 1.0e6;

// How far outside a sheet symbol's box a connection point may sit and still be
// considered riding on that box.
constexpr double kSymbolTol = 1.0;

constexpr int kMaxDepth = 16;
constexpr int kMaxSheets = 200;

QString roleOf(const Entity* e)
{
    return e->extra().value(QStringLiteral("sch.role")).toString();
}

// Geometry of a sheet symbol box: the stroke the importer draws, or the four
// numbers the editor stores. Returns false when the entity carries neither.
bool boxOf(const Document& doc, const EntityId id, double* x, double* y, double* w, double* h)
{
    const Entity* e = doc.entity(id);
    if (!e)
        return false;
    const QJsonObject& x2 = e->extra();
    if (x2.contains(QStringLiteral("sch.boxw"))) {
        *x = x2.value(QStringLiteral("sch.boxx")).toDouble();
        *y = x2.value(QStringLiteral("sch.boxy")).toDouble();
        *w = x2.value(QStringLiteral("sch.boxw")).toDouble();
        *h = x2.value(QStringLiteral("sch.boxh")).toDouble();
        return *w > 0.0 && *h > 0.0;
    }
    if (const auto* poly = dynamic_cast<const PolylineEntity*>(e)) {
        if (poly->vertices().size() < 2)
            return false;
        double minX = poly->vertices().front().pos.x, maxX = minX;
        double minY = poly->vertices().front().pos.y, maxY = minY;
        for (const PolyVertex& v : poly->vertices()) {
            minX = std::min(minX, v.pos.x);
            maxX = std::max(maxX, v.pos.x);
            minY = std::min(minY, v.pos.y);
            maxY = std::max(maxY, v.pos.y);
        }
        *x = minX;
        *y = minY;
        *w = maxX - minX;
        *h = maxY - minY;
        return *w > 0.0 && *h > 0.0;
    }
    return false;
}

// The connection point an anchor entity carries (`sch.connx/conny`, second
// candidate `sch.connx2/conny2`).
bool anchorPoint(const Entity* e, Vec2d* p, Vec2d* p2, bool* hasSecond = nullptr)
{
    const QJsonObject& x = e->extra();
    if (hasSecond)
        *hasSecond = false;
    if (!x.contains(QStringLiteral("sch.connx")))
        return false;
    *p = Vec2d{x.value(QStringLiteral("sch.connx")).toDouble(),
               x.value(QStringLiteral("sch.conny")).toDouble()};
    if (x.contains(QStringLiteral("sch.connx2"))) {
        *p2 = Vec2d{x.value(QStringLiteral("sch.connx2")).toDouble(),
                    x.value(QStringLiteral("sch.conny2")).toDouble()};
        if (hasSecond)
            *hasSecond = true;
    }
    return true;
}

QString entityName(const Entity* e)
{
    const QJsonObject& x = e->extra();
    const QString tagged = x.value(QStringLiteral("sch.name")).toString();
    if (!tagged.isEmpty())
        return tagged.trimmed();
    if (const auto* t = dynamic_cast<const TextEntity*>(e))
        return t->text().trimmed();
    return QString();
}

void translate(ConductorSet& set, double dx, const QString& label)
{
    for (Conductor& c : set.conductors) {
        for (Vec2d& p : c.pts)
            p.x += dx;
        c.sheet = label;
        c.dx = dx;
    }
    for (Vec2d& j : set.junctions)
        j.x += dx;
    for (Anchor& a : set.anchors) {
        for (Vec2d& p : a.cands)
            p.x += dx;
        a.sheet = label;
        a.dx = dx;
    }
}

void mergeInto(ConductorSet& into, ConductorSet& from)
{
    into.conductors.insert(into.conductors.end(),
                           std::make_move_iterator(from.conductors.begin()),
                           std::make_move_iterator(from.conductors.end()));
    into.junctions.insert(into.junctions.end(), from.junctions.begin(), from.junctions.end());
    into.anchors.insert(into.anchors.end(), std::make_move_iterator(from.anchors.begin()),
                        std::make_move_iterator(from.anchors.end()));
    for (auto& [ref, acc] : from.components) {
        ComponentAcc& dst = into.components[ref];
        dst.seen = dst.seen || acc.seen;
        if (dst.value.isEmpty())
            dst.value = acc.value;
        if (dst.footprint.isEmpty())
            dst.footprint = acc.footprint;
        if (dst.libref.isEmpty())
            dst.libref = acc.libref;
        dst.pinCount += acc.pinCount;
    }
    const ConnectivityCounts& c = from.counts;
    into.counts.entities += c.entities;
    into.counts.wires += c.wires;
    into.counts.buses += c.buses;
    into.counts.busEntries += c.busEntries;
    into.counts.junctions += c.junctions;
    into.counts.labels += c.labels;
    into.counts.powerPorts += c.powerPorts;
    into.counts.ports += c.ports;
    into.counts.noErc += c.noErc;
    into.counts.symbols += c.symbols;
    into.counts.symbolPins += c.symbolPins;
    into.counts.pins += c.pins;
    into.counts.pinsWithComponent += c.pinsWithComponent;
    into.counts.sheetSymbols += c.sheetSymbols;
    into.counts.sheetEntries += c.sheetEntries;
    for (auto& k : from.keepAlive)
        into.keepAlive.push_back(std::move(k));
}

struct Node {
    const Document* doc = nullptr;
    QString path;   // instance path, "" at the root
    QString label;  // display label used in the netlist and in messages
    QString name;   // sheet name (SHEETNAME) or the file's base name
    QString file;   // absolute file of the instance, "" at the root
    QStringList ancestors; // absolute files above this one, for cycle detection
    QString portKeyPrefix; // "" at the root, else "entry|<parent path>|<k>"
    int depth = 0;
};

QString baseLabel(const Document& root)
{
    const QString p = root.filePath();
    if (p.isEmpty())
        return QStringLiteral("root");
    const QString base = QFileInfo(p).completeBaseName();
    return base.isEmpty() ? QStringLiteral("root") : base;
}

} // namespace

QString hierarchyKey(const QString& instancePath, int symbolIndex, const QString& name)
{
    return QStringLiteral("entry|%1|%2|%3")
        .arg(instancePath.isEmpty() ? QStringLiteral("/") : instancePath)
        .arg(symbolIndex)
        .arg(name);
}

std::vector<SheetSymbolRef> sheetSymbols(const Document& doc)
{
    std::vector<SheetSymbolRef> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || roleOf(e) != QLatin1String("sheetsymbol"))
            continue;
        SheetSymbolRef ref;
        ref.entity = id;
        ref.file = e->extra().value(QStringLiteral("sch.sheetfile")).toString().trimmed();
        ref.name = e->extra().value(QStringLiteral("sch.sheetname")).toString().trimmed();
        if (!boxOf(doc, id, &ref.x, &ref.y, &ref.w, &ref.h))
            continue; // no geometry: nothing can ride on it
        out.push_back(std::move(ref));
    }
    // Entries ride on the SMALLEST box that contains their connection point,
    // so nested symbols (a sheet symbol drawn inside another one) stay correct.
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || roleOf(e) != QLatin1String("sheetentry"))
            continue;
        Vec2d p, p2;
        if (!anchorPoint(e, &p, &p2))
            continue;
        int best = -1;
        double bestArea = 0.0;
        for (size_t k = 0; k < out.size(); ++k) {
            const SheetSymbolRef& s = out[k];
            if (p.x < s.x - kSymbolTol || p.x > s.x + s.w + kSymbolTol || p.y < s.y - kSymbolTol
                || p.y > s.y + s.h + kSymbolTol)
                continue;
            const double area = s.w * s.h;
            if (best < 0 || area < bestArea) {
                best = int(k);
                bestArea = area;
            }
        }
        if (best < 0)
            continue;
        const QString name = entityName(e);
        if (!name.isEmpty() && !out[size_t(best)].entries.contains(name))
            out[size_t(best)].entries.append(name);
    }
    return out;
}

ProjectSheets buildProjectNetlist(const Document& root)
{
    ProjectSheets ps;

    const std::vector<SheetSymbolRef> rootSymbols = sheetSymbols(root);
    const QString rootLabel = baseLabel(root);
    const QString rootDir = root.filePath().isEmpty()
                                ? QString()
                                : QFileInfo(root.filePath()).absolutePath();

    // No sheet symbol: this is a flat sheet. Same builder as always, one sheet.
    // A symbol with nowhere to read the child from is reported, never guessed.
    if (rootSymbols.empty()) {
        ps.netlist = buildNetlist(root);
        ps.netlist.sheets = QStringList{rootLabel};
        ps.ok = true;
        ps.instances.push_back({QString(), rootLabel, rootLabel, root.filePath(), 0});
        return ps;
    }
    if (rootDir.isEmpty()) {
        ps.netlist = buildNetlist(root);
        ps.netlist.sheets = QStringList{rootLabel};
        ps.instances.push_back({QString(), rootLabel, rootLabel, QString(), 0});
        ps.warnings.append(QStringLiteral(
            "hierarchy NOT resolved: the document has no file path, so its %1 sheet "
            "symbol(s) cannot be followed — save it first (only the root sheet was read)")
                               .arg(rootSymbols.size()));
        ps.netlist.warnings += ps.warnings;
        ps.ok = true;
        return ps;
    }

    ConductorSet combined;
    std::vector<std::shared_ptr<Document>> owned; // children kept alive
    std::deque<Node> queue;
    std::vector<SheetInstance> instances;

    Node rootNode;
    rootNode.doc = &root;
    rootNode.label = rootLabel;
    rootNode.name = rootLabel;
    rootNode.file = root.filePath();
    rootNode.ancestors = QStringList{QFileInfo(root.filePath()).absoluteFilePath()};
    queue.push_back(rootNode);

    int index = 0;
    while (!queue.empty() && index < kMaxSheets) {
        Node node = queue.front();
        queue.pop_front();
        const double dx = kSheetSpacing * (index + 1);
        ++index;

        ConductorSet set = gatherConductors(*node.doc);
        // A child sheet's ports answer to its parent's sheet entries: same
        // scoped key on both sides, so the union-find joins exactly the two ends
        // of THAT link and no other port of that name.
        for (Anchor& a : set.anchors)
            if (a.kind == 2 && !node.portKeyPrefix.isEmpty())
                a.key = node.portKeyPrefix + QLatin1Char('|') + a.name;
        translate(set, dx, node.label);
        mergeInto(combined, set);

        instances.push_back({node.path, node.label, node.name, node.file, node.depth});

        if (node.depth >= kMaxDepth) {
            ps.warnings.append(QStringLiteral("sheet '%1': hierarchy deeper than %2 — "
                                              "instances below it were not read")
                                   .arg(node.label)
                                   .arg(kMaxDepth));
            continue;
        }

        const std::vector<SheetSymbolRef> symbols = sheetSymbols(*node.doc);
        QStringList usedLabels;
        for (size_t k = 0; k < symbols.size(); ++k) {
            const SheetSymbolRef& sym = symbols[k];
            const QString symName =
                sym.name.isEmpty() ? QFileInfo(sym.file).completeBaseName() : sym.name;
            const QString prefix = QStringLiteral("entry|%1|%2")
                                       .arg(node.path.isEmpty() ? QStringLiteral("/")
                                                                : node.path)
                                       .arg(k);
            // Port side: key = prefix + "|" + port name, which is exactly
            // hierarchyKey(node.path, k, portName). The entry side below uses the
            // same function, so the two ends agree by construction.

            // The entries riding on this box: one anchor each, on the parent.
            for (const QString& entry : sym.entries) {
                const QString name = entry;
                Anchor a;
                a.name = name;
                a.key = hierarchyKey(node.path, int(k), name);
                a.sheet = node.label;
                a.dx = dx;
                a.kind = 2;
                a.spelled = QStringLiteral("sheet entry");
                // The entry's own connection point, translated into the combined
                // space. Candidates come from the entity, so both the border end
                // and the inward end join (Altium draws them either way).
                for (const EntityId id : node.doc->drawOrder()) {
                    const Entity* e = node.doc->entity(id);
                    if (!e || roleOf(e) != QLatin1String("sheetentry"))
                        continue;
                    if (entityName(e) != name)
                        continue;
                    Vec2d p, p2;
                    bool hasSecond = false;
                    if (!anchorPoint(e, &p, &p2, &hasSecond))
                        continue;
                    // Only the entry that rides on THIS box (same containment rule
                    // as sheetSymbols()).
                    if (p.x < sym.x - kSymbolTol || p.x > sym.x + sym.w + kSymbolTol
                        || p.y < sym.y - kSymbolTol || p.y > sym.y + sym.h + kSymbolTol)
                        continue;
                    a.cands.push_back(Vec2d{p.x + dx, p.y});
                    if (hasSecond)
                        a.cands.push_back(Vec2d{p2.x + dx, p2.y});
                    break;
                }
                if (a.cands.empty())
                    continue; // no geometry: the entry cannot be placed
                combined.anchors.push_back(std::move(a));
            }

            if (sym.file.isEmpty()) {
                ps.warnings.append(
                    QStringLiteral("sheet symbol '%1' on sheet '%2' names no file — its "
                                   "sheet entries are connected to nothing")
                        .arg(symName, node.label));
                continue;
            }

            const QString absChild =
                QFileInfo(QDir(rootDir), sym.file).absoluteFilePath();
            if (node.ancestors.contains(absChild)) {
                ps.warnings.append(
                    QStringLiteral("sheet '%1' is instantiated below itself (cycle through "
                                   "'%2') — that instance was skipped")
                        .arg(node.label, QFileInfo(absChild).fileName()));
                continue;
            }

            OpenFileResult opened = openFileAny(absChild);
            if (!opened.ok || !opened.document) {
                ps.warnings.append(
                    QStringLiteral("sheet symbol '%1' on sheet '%2' points to '%3', which "
                                   "cannot be opened: %4")
                        .arg(symName, node.label, sym.file, opened.error));
                continue;
            }

            // The child's ports, for the two-way check: a port with no entry and
            // an entry with no port are both errors worth naming.
            QSet<QString> childPorts;
            for (const EntityId id : opened.document->drawOrder()) {
                const Entity* e = opened.document->entity(id);
                if (!e || roleOf(e) != QLatin1String("port"))
                    continue;
                const QString n = entityName(e);
                if (!n.isEmpty())
                    childPorts.insert(n);
            }
            for (const QString& entry : sym.entries)
                if (!childPorts.contains(entry))
                    ps.warnings.append(
                        QStringLiteral("sheet entry '%1' on sheet symbol '%2' (sheet '%3') has "
                                       "no hierarchical port of that name in '%4'")
                            .arg(entry, symName, node.label, QFileInfo(sym.file).fileName()));
            for (const QString& port : childPorts)
                if (!sym.entries.contains(port))
                    ps.warnings.append(
                        QStringLiteral("hierarchical port '%1' on sheet '%2' has no sheet entry "
                                       "on its parent symbol '%3' (sheet '%4')")
                            .arg(port, QFileInfo(sym.file).fileName(), symName, node.label));

            QString label = node.label + QLatin1Char('/') + symName;
            if (usedLabels.contains(label))
                label += QStringLiteral("#%1").arg(k + 1);
            usedLabels.append(label);

            Node child;
            child.doc = opened.document.get();
            owned.push_back(std::move(opened.document));
            child.path = node.path.isEmpty() ? symName
                                             : node.path + QLatin1Char('/') + symName;
            child.label = label;
            child.name = symName;
            child.file = absChild;
            child.ancestors = node.ancestors;
            child.ancestors.append(absChild);
            child.portKeyPrefix = prefix;
            child.depth = node.depth + 1;
            queue.push_back(child);
        }
    }

    combined.counts.sheetInstances = int(instances.size());
    ps.netlist = netlistFromSet(combined);
    for (const SheetInstance& si : instances)
        ps.netlist.sheets.append(si.label);
    ps.instances = instances;

    // A net label that actually lands on two sheets is joined (project-global,
    // as the card specifies) — but it is said out loud, never merged silently.
    for (const NetEntry& net : ps.netlist.nets)
        if (net.kind == QLatin1String("label") && net.sheets.size() > 1)
            ps.warnings.append(
                QStringLiteral("net label '%1' joins %2 sheets (%3) — labels are "
                               "project-global in vikiCAD; use hierarchical ports for a "
                               "per-instance net")
                    .arg(net.name)
                    .arg(net.sheets.size())
                    .arg(net.sheets.join(QLatin1Char(' '))));

    if (index >= kMaxSheets)
        ps.warnings.append(QStringLiteral("hierarchy truncated at %1 sheet instances")
                               .arg(kMaxSheets));

    ps.netlist.warnings += ps.warnings;
    ps.ok = true;
    return ps;
}

// ---------------------------------------------------------------------------
// Construction: the parent side of a hierarchy.
// ---------------------------------------------------------------------------
namespace {

std::vector<PolyVertex> toVertices(const std::vector<Vec2d>& pts)
{
    std::vector<PolyVertex> out;
    out.reserve(pts.size());
    for (const Vec2d& p : pts)
        out.push_back(PolyVertex{p, 0.0});
    return out;
}

EntityId addText(Document& doc, const QString& text, const Vec2d& at, double height,
                 const char* role)
{
    auto t = std::make_unique<TextEntity>(at, height, 0.0, text);
    t->setExtraValue(QStringLiteral("sch.role"), QString::fromLatin1(role));
    return doc.addEntity(std::move(t));
}

} // namespace

SheetObjectResult addSheetSymbol(Document& doc, const QString& file, const QString& name,
                                  const Vec2d& at, double w, double h)
{
    SheetObjectResult res;
    const QString trimmedFile = file.trimmed();
    if (trimmedFile.isEmpty()) {
        res.error = QStringLiteral("a sheet symbol needs the file of the sheet it stands for");
        return res;
    }
    if (w <= 1.0 || h <= 1.0) {
        res.error = QStringLiteral("a sheet symbol needs a real size (%1 x %2 mm given)")
                        .arg(w, 0, 'f', 2)
                        .arg(h, 0, 'f', 2);
        return res;
    }
    const QString sheetName =
        name.trimmed().isEmpty() ? QFileInfo(trimmedFile).completeBaseName() : name.trimmed();

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("SHEET"));

    auto box = std::make_unique<PolylineEntity>(
        toVertices({at, Vec2d{at.x + w, at.y}, Vec2d{at.x + w, at.y + h}, Vec2d{at.x, at.y + h}}),
        true);
    box->setWidth(0.2);
    box->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("sheetsymbol"));
    box->setExtraValue(QStringLiteral("sch.sheetfile"), trimmedFile);
    box->setExtraValue(QStringLiteral("sch.sheetname"), sheetName);
    box->setExtraValue(QStringLiteral("sch.boxx"), at.x);
    box->setExtraValue(QStringLiteral("sch.boxy"), at.y);
    box->setExtraValue(QStringLiteral("sch.boxw"), w);
    box->setExtraValue(QStringLiteral("sch.boxh"), h);
    const EntityId id = doc.addEntity(std::move(box));

    addText(doc, trimmedFile, Vec2d{at.x + 0.8, at.y + 0.6}, 2.0, "sheetsymbolfile");
    addText(doc, sheetName, Vec2d{at.x + 0.8, at.y + h - 3.0}, 2.4, "sheetsymbolname");

    if (ownedTx)
        doc.commitTransaction();

    res.ok = true;
    res.id = id;
    res.notes << QStringLiteral("sheet symbol '%1' -> %2 at (%3,%4) %5x%6 mm")
                     .arg(sheetName, trimmedFile)
                     .arg(at.x, 0, 'f', 2)
                     .arg(at.y, 0, 'f', 2)
                     .arg(w, 0, 'f', 2)
                     .arg(h, 0, 'f', 2);
    return res;
}

SheetObjectResult addSheetEntry(Document& doc, const QString& name, const Vec2d& at)
{
    SheetObjectResult res;
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty()) {
        res.error = QStringLiteral("a sheet entry needs a name");
        return res;
    }

    // Which symbol does this point ride on? The smallest box that holds it, the
    // same rule the resolver uses — so what the editor draws is what the
    // netlist follows.
    EntityId owner = kInvalidEntityId;
    double bestArea = 0.0;
    double bx = 0, by = 0, bw = 0, bh = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || roleOf(e) != QLatin1String("sheetsymbol"))
            continue;
        double x = 0, y = 0, w = 0, h = 0;
        if (!boxOf(doc, id, &x, &y, &w, &h))
            continue;
        if (at.x < x - kSymbolTol || at.x > x + w + kSymbolTol || at.y < y - kSymbolTol
            || at.y > y + h + kSymbolTol)
            continue;
        const double area = w * h;
        if (owner == kInvalidEntityId || area < bestArea) {
            owner = id;
            bestArea = area;
            bx = x;
            by = y;
            bw = w;
            bh = h;
        }
    }
    if (owner == kInvalidEntityId) {
        res.error = QStringLiteral("no sheet symbol holds (%1,%2) — place the symbol first "
                                   "(SHEET <file> <x,y> <w,h>)")
                        .arg(at.x, 0, 'f', 2)
                        .arg(at.y, 0, 'f', 2);
        return res;
    }

    // Snap to the NEAREST BORDER POINT: that is where the parent's wire attaches.
    // Only the coordinate ALONG the edge is clamped — the coordinate that
    // defines the edge must stay exactly on it, or the entry would sit 0.5 mm
    // inside the box and connect to nothing.
    const double dl = std::abs(at.x - bx), dr = std::abs(at.x - (bx + bw));
    const double db = std::abs(at.y - by), dt = std::abs(at.y - (by + bh));
    const double m = std::min(std::min(dl, dr), std::min(db, dt));
    const double yIn = std::clamp(at.y, by + 0.5, by + bh - 0.5);
    const double xIn = std::clamp(at.x, bx + 0.5, bx + bw - 0.5);
    Vec2d conn = at;
    Vec2d inward{1, 0};
    if (m == dl) {
        conn = Vec2d{bx, yIn};
        inward = Vec2d{1, 0};
    } else if (m == dr) {
        conn = Vec2d{bx + bw, yIn};
        inward = Vec2d{-1, 0};
    } else if (m == db) {
        conn = Vec2d{xIn, by};
        inward = Vec2d{0, 1};
    } else {
        conn = Vec2d{xIn, by + bh};
        inward = Vec2d{0, -1};
    }

    // Then the ELECTRICAL magnet, as everywhere else in the wiring layer: a
    // border point within kSnapTol of a wire end or a pin tip IS that target, so
    // an entry dropped "on the border near the wire" really connects to it.
    {
        ConductorSet existing = gatherConductors(doc);
        const WiringSnap hit = snapPoint(existing, conn, SnapOptions{true, kSnapTol, 0.0});
        if (hit.hit())
            conn = hit.point;
    }

    const double depth = 2.5;
    const double half = 1.2;
    const Vec2d far{conn.x + inward.x * depth, conn.y + inward.y * depth};
    // The glyph: from the border point inward, widened across the entry.
    const Vec2d across{inward.y, inward.x};
    const std::vector<Vec2d> glyph{
        conn,
        Vec2d{conn.x + across.x * half, conn.y + across.y * half},
        Vec2d{far.x + across.x * half, far.y + across.y * half},
        far};

    const bool ownedTx = !doc.inTransaction();
    if (ownedTx)
        doc.beginTransaction(QStringLiteral("SHEETENTRY"));

    auto gl = std::make_unique<PolylineEntity>(toVertices(glyph), false);
    gl->setWidth(0.2);
    gl->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("sheetentryglyph"));
    gl->setExtraValue(QStringLiteral("sch.sheety"), QStringLiteral("entry"));
    doc.addEntity(std::move(gl));

    const Vec2d labelAt{far.x + across.x * (half + 0.4), far.y + across.y * (half + 0.4) - 0.6};
    auto t = std::make_unique<TextEntity>(labelAt, 1.8, 0.0, trimmed);
    t->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("sheetentry"));
    t->setExtraValue(QStringLiteral("sch.name"), trimmed);
    t->setExtraValue(QStringLiteral("sch.connx"), conn.x);
    t->setExtraValue(QStringLiteral("sch.conny"), conn.y);
    t->setExtraValue(QStringLiteral("sch.connx2"), far.x);
    t->setExtraValue(QStringLiteral("sch.conny2"), far.y);
    const EntityId id = doc.addEntity(std::move(t));

    if (ownedTx)
        doc.commitTransaction();

    res.ok = true;
    res.id = id;
    res.notes << QStringLiteral("sheet entry '%1' on the symbol border at (%2,%3), body "
                                "inward to (%4,%5)")
                     .arg(trimmed)
                     .arg(conn.x, 0, 'f', 2)
                     .arg(conn.y, 0, 'f', 2)
                     .arg(far.x, 0, 'f', 2)
                     .arg(far.y, 0, 'f', 2);
    return res;
}

} // namespace sch
} // namespace viki
