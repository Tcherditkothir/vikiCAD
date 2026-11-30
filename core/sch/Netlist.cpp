#include "sch/Netlist.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

#include <QJsonArray>
#include <QJsonObject>

#include "sch/Geometry.h"

namespace viki {
namespace sch {
namespace {

// The conductors, junctions, anchors and components come from sch/Geometry —
// the ONE place the connection rule lives, shared with the wiring editor. What
// follows is only the union-find and the naming/reporting on top of it.

// Union-find over conductor indices; `size` is grown lazily.
struct Dsu {
    std::vector<int> parent;
    int add()
    {
        parent.push_back(int(parent.size()));
        return int(parent.size()) - 1;
    }
    int find(int a)
    {
        while (parent[a] != a) {
            parent[a] = parent[parent[a]];
            a = parent[a];
        }
        return a;
    }
    void unite(int a, int b)
    {
        a = find(a);
        b = find(b);
        if (a != b)
            parent[b] = a;
    }
};

QString pinRef(const NetPin& p)
{
    const QString d = p.designator.isEmpty() ? QStringLiteral("?") : p.designator;
    return d + QLatin1Char('-') + p.pin;
}

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)")
        .arg(p.x, 0, 'f', 3)
        .arg(p.y, 0, 'f', 3);
}

} // namespace

Netlist buildNetlist(const Document& doc)
{
    // One reading of the document, shared with the wiring editor (S3.2): the
    // rule that decides what touches what lives in sch/Geometry, not here.
    ConductorSet set = gatherConductors(doc);
    return netlistFromSet(set);
}

Netlist netlistFromSet(ConductorSet& set)
{
    Netlist nl;
    const std::vector<Conductor>& conds = set.conductors;
    const std::vector<Vec2d>& junctions = set.junctions;
    const std::vector<Anchor>& anchors = set.anchors;

    nl.stats.entities = set.counts.entities;
    nl.stats.wires = set.counts.wires;
    nl.stats.buses = set.counts.buses;
    nl.stats.busEntries = set.counts.busEntries;
    nl.stats.junctions = set.counts.junctions;
    nl.stats.labels = set.counts.labels;
    nl.stats.powerPorts = set.counts.powerPorts;
    nl.stats.ports = set.counts.ports;
    nl.stats.symbols = set.counts.symbols;
    nl.stats.symbolPins = set.counts.symbolPins;
    nl.stats.pins = set.counts.pins;
    nl.stats.pinsWithComponent = set.counts.pinsWithComponent;

    // ------------------------------------------------------------ geometry
    Dsu dsu;
    for (size_t i = 0; i < conds.size(); ++i)
        dsu.add();

    // Both queries are the editor's snap targets too: `touching` = connection
    // points (wire vertices, pin tips), `passingThrough` = a segment's interior.
    const auto touching = [&set](const Vec2d& p) { return conductorsAt(set, p); };
    const auto passingThrough = [&set](const Vec2d& p) { return wiresThrough(set, p); };

    const auto joinAll = [&dsu](const std::vector<int>& a, const std::vector<int>& b) {
        int first = -1;
        for (const int i : a) {
            if (first < 0)
                first = i;
            else
                dsu.unite(first, i);
        }
        for (const int i : b) {
            if (first < 0)
                first = i;
            else
                dsu.unite(first, i);
        }
        return first;
    };

    // Every wire vertex and every pin tip: a conductor that reaches a point
    // with an END there joins whatever passes through that point (T rule). A
    // pure crossing (two interiors) joins nothing without a junction.
    for (const Conductor& c : conds) {
        const size_t last = c.pin ? 1 : c.pts.size() - 1;
        for (size_t k = 0; k <= last && k < c.pts.size(); ++k) {
            if (c.pin && k == 0)
                continue;
            const Vec2d& p = c.pts[k];
            const std::vector<int> s = touching(p);
            if (s.empty())
                continue;
            joinAll(s, passingThrough(p));
        }
    }

    // Junctions join every conductor at their point, interiors included.
    for (const Vec2d& j : junctions) {
        std::vector<int> s = touching(j);
        const std::vector<int> t = passingThrough(j);
        s.insert(s.end(), t.begin(), t.end());
        if (s.size() >= 2)
            joinAll(s, {});
    }

    // ---------------------------------------------------------------- names
    struct NamedNode {
        int cond = -1;
        QString name;
        QString key;
        QString sheet;
        int kind = 0;
    };
    std::vector<NamedNode> named;
    for (const Anchor& a : anchors) {
        std::vector<int> s;
        for (const Vec2d& cand : a.cands) {
            s = touching(cand);
            const std::vector<int> t = passingThrough(cand);
            s.insert(s.end(), t.begin(), t.end());
            if (!s.empty())
                break; // first candidate that lands on a conductor wins
        }
        if (s.empty()) {
            // Named at a point that touches nothing: reported WITH its sheet, so
            // a dangling hierarchical port is never silent (S3.4).
            if (a.sheet.isEmpty())
                nl.warnings.append(QStringLiteral("%1 '%2' at %3 attaches to no wire")
                                       .arg(a.spelled, a.name, coord(a.cands.front())));
            else
                nl.warnings.append(
                    QStringLiteral("%1 '%2' on sheet '%3' at %4 attaches to no wire")
                        .arg(a.spelled, a.name, a.sheet,
                             coord(Vec2d{a.cands.front().x - a.dx, a.cands.front().y})));
            continue;
        }
        const int first = joinAll(s, {});
        named.push_back({dsu.find(first), a.name, a.key, a.sheet, a.kind});
    }

    // Names join nodes: net labels and ports by name on this sheet, power
    // ports globally by name. A `key` (hierarchical entry ↔ child port) is a
    // scoped name: it joins exactly the two ends of one hierarchical link.
    {
        std::map<std::tuple<int, QString>, int> byName;
        for (const NamedNode& n : named) {
            const int root = dsu.find(n.cond);
            const auto key = std::make_tuple(n.kind, n.key.isEmpty() ? n.name : n.key);
            const auto it = byName.find(key);
            if (it == byName.end())
                byName.emplace(key, root);
            else
                dsu.unite(it->second, root);
        }
    }

    // ----------------------------------------------------------------- nets
    std::map<int, std::vector<size_t>> pinsByRoot; // cond indices of pins
    std::map<int, int> conductorsByRoot;           // wires + pins per node
    for (size_t i = 0; i < conds.size(); ++i) {
        ++conductorsByRoot[dsu.find(int(i))];
        if (conds[i].pin)
            pinsByRoot[dsu.find(int(i))].push_back(i);
    }

    // Wire ENTITIES per node, in conductor order (which is draw order): what a
    // selection needs to reach the copper of a named net (NetEntry::wires).
    std::map<int, std::vector<EntityId>> wiresByRoot;
    for (size_t i = 0; i < conds.size(); ++i)
        if (!conds[i].pin && conds[i].id != kInvalidEntityId)
            wiresByRoot[dsu.find(int(i))].push_back(conds[i].id);

    std::map<int, QString> powerName, portName, labelName;
    std::map<int, QStringList> labelsByRoot;
    for (const NamedNode& n : named) {
        const int root = dsu.find(n.cond);
        if (n.kind == 1 && !powerName.count(root))
            powerName[root] = n.name;
        else if (n.kind == 2 && !portName.count(root))
            portName[root] = n.name;
        else if (n.kind == 0 && !labelName.count(root))
            labelName[root] = n.name;
        if (n.kind != 1 && !labelsByRoot[root].contains(n.name))
            labelsByRoot[root].append(n.name);
        if (n.kind == 1 && !labelsByRoot[root].contains(n.name))
            labelsByRoot[root].append(n.name);
    }

    // Roots that carry something worth reporting: pins or a name.
    std::map<int, NetEntry> netsByRoot;
    int autoIndex = 0;
    for (const auto& [root, pinIdx] : pinsByRoot) {
        NetEntry net;
        if (powerName.count(root)) {
            net.name = powerName[root];
            net.kind = QStringLiteral("power");
        } else if (portName.count(root)) {
            net.name = portName[root];
            net.kind = QStringLiteral("port");
        } else if (labelName.count(root)) {
            net.name = labelName[root];
            net.kind = QStringLiteral("label");
        }
        net.labels = labelsByRoot[root];

        for (const size_t i : pinIdx) {
            // Identity was captured on the conductor itself: a pin flattened out
            // of a symbol has no document entity to read here.
            NetPin p;
            p.designator = conds[i].designator;
            p.pin = conds[i].pinnumber;
            p.name = conds[i].pinname;
            p.sheet = conds[i].sheet;
            p.entity = conds[i].id;
            if (!p.sheet.isEmpty() && !net.sheets.contains(p.sheet))
                net.sheets.append(p.sheet);
            net.pins.push_back(std::move(p));
        }
        std::sort(net.pins.begin(), net.pins.end(), [](const NetPin& a, const NetPin& b) {
            return a.designator == b.designator ? a.pin < b.pin : a.designator < b.designator;
        });

        if (net.name.isEmpty() && net.pins.size() == 1 && conductorsByRoot[root] == 1) {
            // A pin that touches no other conductor and carries no name is an
            // orphan, not a net: it goes to orphan-pin and stays out of the
            // netlist. A pin on a dangling stub (one wire, no name) IS a
            // one-pin net — the wire is there, the pin is not floating.
            const NetPin& p = net.pins.front();
            const Vec2d tip = conds[pinIdx.front()].pts.back();
            nl.orphans.push_back({p.designator, p.pin, p.name,
                                  Vec2d{tip.x - conds[pinIdx.front()].dx, tip.y}, p.sheet});
            continue;
        }
        if (net.name.isEmpty())
            net.name = QStringLiteral("NetC%1").arg(++autoIndex);
        if (net.kind.isEmpty())
            net.kind = QStringLiteral("auto");
        netsByRoot[root] = std::move(net);
    }

    // Named nets with no pin at all still describe the sheet's wiring.
    for (const auto& [root, name] : powerName)
        if (!netsByRoot.count(root)) {
            NetEntry net;
            net.name = name;
            net.kind = QStringLiteral("power");
            net.labels = labelsByRoot[root];
            netsByRoot[root] = std::move(net);
        }
    for (const auto& [root, name] : portName)
        if (!netsByRoot.count(root)) {
            NetEntry net;
            net.name = name;
            net.kind = QStringLiteral("port");
            net.labels = labelsByRoot[root];
            netsByRoot[root] = std::move(net);
        }

    for (auto& [root, net] : netsByRoot) {
        // The wires of this net, in draw order (see NetEntry::wires): one pass
        // over the conductors, keyed by root, rather than one pass per net.
        const auto it = wiresByRoot.find(root);
        if (it != wiresByRoot.end())
            net.wires = it->second;
        nl.nets.push_back(std::move(net));
    }

    std::sort(nl.nets.begin(), nl.nets.end(), [](const NetEntry& a, const NetEntry& b) {
        if (a.kind != b.kind)
            return a.kind < b.kind;
        return a.name < b.name;
    });

    std::sort(nl.orphans.begin(), nl.orphans.end(), [](const OrphanPin& a, const OrphanPin& b) {
        return a.designator == b.designator ? a.pin < b.pin : a.designator < b.designator;
    });

    // ----------------------------------------------------------- components
    for (const auto& [ref, acc] : set.components) {
        ComponentRec c;
        c.designator = ref;
        c.value = acc.value;
        c.footprint = acc.footprint;
        c.libref = acc.libref;
        c.pins = acc.pinCount;
        nl.components.push_back(std::move(c));
    }
    std::sort(nl.components.begin(), nl.components.end(),
              [](const ComponentRec& a, const ComponentRec& b) {
                  return a.designator < b.designator;
              });

    // ------------------------------------------------------------------ BOM
    {
        std::map<std::tuple<QString, QString, QString>, BomLine> lines;
        for (const ComponentRec& c : nl.components) {
            if (c.pins == 0)
                continue; // unplaced / graphic-only part: not in a BOM
            auto& line = lines[std::make_tuple(c.value, c.footprint, c.libref)];
            line.value = c.value;
            line.footprint = c.footprint;
            line.libref = c.libref;
            line.refs.append(c.designator);
            ++line.qty;
        }
        for (auto& [key, line] : lines) {
            line.refs.sort();
            nl.bom.push_back(std::move(line));
        }
        std::sort(nl.bom.begin(), nl.bom.end(), [](const BomLine& a, const BomLine& b) {
            if (a.value != b.value)
                return a.value < b.value;
            if (a.footprint != b.footprint)
                return a.footprint < b.footprint;
            return a.libref < b.libref;
        });
    }

    nl.stats.components = int(nl.components.size());
    nl.stats.nets = int(nl.nets.size());
    nl.stats.sheetSymbols = set.counts.sheetSymbols;
    nl.stats.sheetEntries = set.counts.sheetEntries;
    nl.stats.sheets = std::max(1, set.counts.sheetInstances);
    nl.stats.namedNets = 0;
    for (const NetEntry& n : nl.nets)
        if (n.kind != QLatin1String("auto"))
            ++nl.stats.namedNets;
    if (nl.stats.components == 0)
        nl.warnings.append(QStringLiteral("no component found — the document carries no "
                                          "schematic roles (sch.role)"));
    return nl;
}

QJsonObject netlistToJson(const Netlist& nl)
{
    QJsonObject root;
    root.insert(QStringLiteral("units"), QStringLiteral("mm"));
    QJsonObject stats;
    stats.insert(QStringLiteral("entities"), nl.stats.entities);
    stats.insert(QStringLiteral("components"), nl.stats.components);
    stats.insert(QStringLiteral("pins"), nl.stats.pins);
    stats.insert(QStringLiteral("symbols"), nl.stats.symbols);
    stats.insert(QStringLiteral("symbol_pins"), nl.stats.symbolPins);
    stats.insert(QStringLiteral("pins_with_component"), nl.stats.pinsWithComponent);
    stats.insert(QStringLiteral("wires"), nl.stats.wires);
    stats.insert(QStringLiteral("buses"), nl.stats.buses);
    stats.insert(QStringLiteral("bus_entries"), nl.stats.busEntries);
    stats.insert(QStringLiteral("junctions"), nl.stats.junctions);
    stats.insert(QStringLiteral("net_labels"), nl.stats.labels);
    stats.insert(QStringLiteral("power_ports"), nl.stats.powerPorts);
    stats.insert(QStringLiteral("ports"), nl.stats.ports);
    stats.insert(QStringLiteral("nets"), nl.stats.nets);
    stats.insert(QStringLiteral("named_nets"), nl.stats.namedNets);
    stats.insert(QStringLiteral("sheets"), nl.stats.sheets);
    stats.insert(QStringLiteral("sheet_symbols"), nl.stats.sheetSymbols);
    stats.insert(QStringLiteral("sheet_entries"), nl.stats.sheetEntries);
    stats.insert(QStringLiteral("orphan_pins"), int(nl.orphans.size()));
    root.insert(QStringLiteral("stats"), stats);

    QJsonArray sheets;
    for (const QString& s : nl.sheets)
        sheets.append(s);
    root.insert(QStringLiteral("sheets"), sheets);

    QJsonArray comps;
    for (const ComponentRec& c : nl.components) {
        QJsonObject o;
        o.insert(QStringLiteral("designator"), c.designator);
        o.insert(QStringLiteral("value"), c.value);
        o.insert(QStringLiteral("footprint"), c.footprint);
        o.insert(QStringLiteral("libref"), c.libref);
        o.insert(QStringLiteral("pins"), c.pins);
        comps.append(o);
    }
    root.insert(QStringLiteral("components"), comps);

    QJsonArray nets;
    for (const NetEntry& n : nl.nets) {
        QJsonObject o;
        o.insert(QStringLiteral("name"), n.name);
        o.insert(QStringLiteral("kind"), n.kind);
        o.insert(QStringLiteral("pin_count"), int(n.pins.size()));
        QJsonArray labels;
        for (const QString& l : n.labels)
            labels.append(l);
        o.insert(QStringLiteral("labels"), labels);
        QJsonArray netSheets;
        for (const QString& sh : n.sheets)
            netSheets.append(sh);
        o.insert(QStringLiteral("sheets"), netSheets);
        QJsonArray pins;
        for (const NetPin& p : n.pins) {
            QJsonObject po;
            po.insert(QStringLiteral("designator"), p.designator);
            po.insert(QStringLiteral("pin"), p.pin);
            po.insert(QStringLiteral("name"), p.name);
            if (!p.sheet.isEmpty())
                po.insert(QStringLiteral("sheet"), p.sheet);
            pins.append(po);
        }
        o.insert(QStringLiteral("pins"), pins);
        nets.append(o);
    }
    root.insert(QStringLiteral("nets"), nets);

    QJsonArray orphans;
    for (const OrphanPin& p : nl.orphans) {
        QJsonObject o;
        o.insert(QStringLiteral("designator"), p.designator);
        o.insert(QStringLiteral("pin"), p.pin);
        o.insert(QStringLiteral("name"), p.name);
        if (!p.sheet.isEmpty())
            o.insert(QStringLiteral("sheet"), p.sheet);
        o.insert(QStringLiteral("tip"), QJsonArray{p.tip.x, p.tip.y});
        orphans.append(o);
    }
    root.insert(QStringLiteral("orphan_pins"), orphans);

    QJsonArray bom;
    for (const BomLine& b : nl.bom) {
        QJsonObject o;
        o.insert(QStringLiteral("qty"), b.qty);
        o.insert(QStringLiteral("value"), b.value);
        o.insert(QStringLiteral("footprint"), b.footprint);
        o.insert(QStringLiteral("libref"), b.libref);
        QJsonArray refs;
        for (const QString& r : b.refs)
            refs.append(r);
        o.insert(QStringLiteral("refs"), refs);
        bom.append(o);
    }
    root.insert(QStringLiteral("bom"), bom);

    QJsonArray warnings;
    for (const QString& w : nl.warnings)
        warnings.append(w);
    root.insert(QStringLiteral("warnings"), warnings);
    return root;
}

QString netlistToText(const Netlist& nl)
{
    QStringList out;
    out << QStringLiteral("netlist: entities=%1 components=%2 pins=%3 nets=%4 "
                          "named=%5 orphans=%6")
               .arg(nl.stats.entities)
               .arg(nl.stats.components)
               .arg(nl.stats.pins)
               .arg(nl.stats.nets)
               .arg(nl.stats.namedNets)
               .arg(nl.orphans.size());
    out << QStringLiteral("objects: wire=%1 bus=%2 busentry=%3 junction=%4 netlabel=%5 "
                          "powerport=%6 port=%7 noerc=%8 pins_with_component=%9")
               .arg(nl.stats.wires)
               .arg(nl.stats.buses)
               .arg(nl.stats.busEntries)
               .arg(nl.stats.junctions)
               .arg(nl.stats.labels)
               .arg(nl.stats.powerPorts)
               .arg(nl.stats.ports)
               .arg(nl.stats.noErc)
               .arg(nl.stats.pinsWithComponent);
    if (nl.stats.symbols > 0)
        out << QStringLiteral("symbols: blocks=%1 pins=%2 (pins flattened from the block "
                              "definitions, transformed by their insert)")
                   .arg(nl.stats.symbols)
                   .arg(nl.stats.symbolPins);
    if (nl.stats.sheets > 1 || nl.stats.sheetSymbols > 0)
        out << QStringLiteral("hierarchy: sheets=%1 symbols=%2 entries=%3")
                   .arg(nl.stats.sheets)
                   .arg(nl.stats.sheetSymbols)
                   .arg(nl.stats.sheetEntries);
    for (const QString& s : nl.sheets)
        out << QStringLiteral("sheet %1").arg(s);

    for (const NetEntry& n : nl.nets) {
        QStringList refs;
        for (const NetPin& p : n.pins) {
            const QString ref = p.name.isEmpty() ? pinRef(p)
                                                 : QStringLiteral("%1(%2)").arg(pinRef(p),
                                                                               p.name);
            refs << (p.sheet.isEmpty() ? ref : ref + QLatin1Char('@') + p.sheet);
        }
        const QString span = n.sheets.size() > 1
                                 ? QStringLiteral(" sheets=%1").arg(n.sheets.size())
                                 : QString();
        out << QStringLiteral("net %1 kind=%2 pins=%3%4: %5")
                   .arg(n.name, n.kind)
                   .arg(n.pins.size())
                   .arg(span)
                   .arg(refs.join(QLatin1Char(' ')));
    }
    for (const OrphanPin& p : nl.orphans)
        out << QStringLiteral("orphan-pin %1-%2(%3)%4 at=%5")
                   .arg(p.designator.isEmpty() ? QStringLiteral("?") : p.designator,
                        p.pin, p.name,
                        p.sheet.isEmpty() ? QString() : QLatin1Char('@') + p.sheet,
                        coord(p.tip));
    for (const QString& w : nl.warnings)
        out << QStringLiteral("warning: %1").arg(w);
    out << bomToText(nl);
    return out.join(QLatin1Char('\n'));
}

QString bomToText(const Netlist& nl)
{
    QStringList out;
    out << QStringLiteral("bom: lines=%1 components=%2").arg(nl.bom.size()).arg(nl.stats.components);
    for (const BomLine& b : nl.bom)
        out << QStringLiteral("bom %1 value=\"%2\" footprint=\"%3\" part=\"%4\": %5")
                   .arg(b.qty)
                   .arg(b.value, b.footprint, b.libref,
                        b.refs.join(QLatin1Char(' ')));
    return out.join(QLatin1Char('\n'));
}

} // namespace sch
} // namespace viki
