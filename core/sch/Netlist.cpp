#include "sch/Netlist.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

#include <QJsonArray>
#include <QJsonObject>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"

namespace viki {
namespace sch {
namespace {

constexpr double kEps = 1e-6;

bool samePoint(const Vec2d& a, const Vec2d& b)
{
    return std::abs(a.x - b.x) < kEps && std::abs(a.y - b.y) < kEps;
}

// Parameter of the projection of p on segment [a,b], clamped to [0,1];
// `dist` receives the distance from p to the segment.
double projectOnSegment(const Vec2d& p, const Vec2d& a, const Vec2d& b, double* dist,
                        double* segLen)
{
    const double dx = b.x - a.x, dy = b.y - a.y;
    const double len2 = dx * dx + dy * dy;
    if (len2 <= 0.0) {
        *segLen = 0.0;
        *dist = std::hypot(p.x - a.x, p.y - a.y);
        return 0.0;
    }
    double t = ((p.x - a.x) * dx + (p.y - a.y) * dy) / len2;
    t = std::clamp(t, 0.0, 1.0);
    const double qx = a.x + t * dx, qy = a.y + t * dy;
    *segLen = std::sqrt(len2);
    *dist = std::hypot(p.x - qx, p.y - qy);
    return t;
}

// One conductor: a wire polyline (its vertices) or a pin (body end, tip).
struct Cond {
    EntityId id = kInvalidEntityId;
    bool pin = false;
    std::vector<Vec2d> pts;
    // Pin identity, captured when the conductor is built: a pin flattened out
    // of a block reference has no document entity of its own to read later.
    QString designator;
    QString pinnumber;
    QString pinname;
};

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

struct Anchor {
    std::vector<Vec2d> cands; // anchor candidates, best first (ports: both ends)
    QString name;
    int kind = 0; // 0 = net label, 1 = power port, 2 = hierarchical port
    QString spelled; // "label"/"power"/"port" for messages
};

struct CompAcc {
    QString value;
    QString footprint;
    QString libref;
    int pinCount = 0;
    bool seen = false;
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

// A block reference whose definition carries `sch.role="pin"` entities is a
// SYMBOL (S3.1): its pins are the part's electrical interface, so they are
// flattened here through the insert transform (position · rotation · mirror),
// exactly as the renderer expands the block. The clones live only for this
// call — nothing is written to the document, the netlist stays a pure function.
void flattenSymbol(const Document& doc, const InsertEntity& ins,
                   std::vector<std::unique_ptr<Entity>>& out, Netlist& nl)
{
    const BlockDef* def = doc.blockByName(ins.blockName);
    if (!def)
        return;
    const bool hasPin =
        std::any_of(def->entities.begin(), def->entities.end(), [](const auto& e) {
            return dynamic_cast<const PolylineEntity*>(e.get())
                   && e->extra().value(QStringLiteral("sch.role")).toString()
                          == QLatin1String("pin");
        });
    if (!hasPin)
        return; // an ordinary block (title block, pad flash): not a part

    const Xform2d xf = ins.insertXform(def->basePoint);
    const QString designator = ins.attributes.value(QStringLiteral("DESIGNATOR")).toString();
    ++nl.stats.symbols;
    for (const auto& e : def->entities) {
        if (e->extra().value(QStringLiteral("sch.role")).toString() != QLatin1String("pin"))
            continue;
        auto ghost = e->clone();
        ghost->transform(xf);
        QJsonObject x = ghost->extra();
        x[QStringLiteral("sch.comp")] =
            designator.isEmpty() ? QStringLiteral("%1?").arg(ins.blockName) : designator;
        x[QStringLiteral("sch.compvalue")] =
            ins.attributes.value(QStringLiteral("VALUE")).toString();
        x[QStringLiteral("sch.compref")] = ins.blockName;
        x[QStringLiteral("sch.compfp")] =
            ins.attributes.value(QStringLiteral("FOOTPRINT")).toString();
        // The block's own tip tags describe the UNROTATED pin: the tip must be
        // recomputed after the transform or a rotated symbol would connect at
        // the wrong point. The drawn segment already ends on the electrical tip.
        if (const auto* poly = dynamic_cast<const PolylineEntity*>(ghost.get())) {
            x[QStringLiteral("sch.tipx")] = poly->vertices().back().pos.x;
            x[QStringLiteral("sch.tipy")] = poly->vertices().back().pos.y;
        }
        ghost->setExtra(x);
        ++nl.stats.symbolPins;
        out.push_back(std::move(ghost));
    }
}

} // namespace

Netlist buildNetlist(const Document& doc)
{
    Netlist nl;

    std::vector<Cond> conds;
    std::vector<Vec2d> junctions;
    std::vector<Anchor> anchors;
    std::map<QString, CompAcc> comps;

    std::vector<EntityId> pinEntities;

    // Symbol pins are flattened before the walk: `work` holds the entity views
    // to interpret, `synthesized` keeps the block clones alive for the call.
    std::vector<std::unique_ptr<Entity>> synthesized;
    std::vector<const Entity*> work;
    work.reserve(doc.drawOrder().size());
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        ++nl.stats.entities;
        if (const auto* ins = dynamic_cast<const InsertEntity*>(e)) {
            flattenSymbol(doc, *ins, synthesized, nl);
            continue;
        }
        work.push_back(e);
    }
    // Flattened symbol pins join the walk after the document entities, so a pin
    // and a wire drawn at the same point meet in the geometry below.
    for (const auto& ghost : synthesized)
        work.push_back(ghost.get());

    for (const Entity* e : work) {
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("sch.role")).toString();
        if (role.isEmpty())
            continue;

        if (role == QLatin1String("pin")) {
            const auto* poly = dynamic_cast<const PolylineEntity*>(e);
            if (!poly || poly->vertices().size() < 2)
                continue;
            ++nl.stats.pins;
            pinEntities.push_back(e->id());
            Cond c;
            c.id = e->id();
            c.pin = true;
            c.pts.push_back(poly->vertices().front().pos);
            // The electrical end is the tagged tip, not the last drawn vertex,
            // in case a future importer ever draws the line the other way.
            if (x.contains(QStringLiteral("sch.tipx")))
                c.pts.push_back(Vec2d{x.value(QStringLiteral("sch.tipx")).toDouble(),
                                      x.value(QStringLiteral("sch.tipy")).toDouble()});
            else
                c.pts.push_back(poly->vertices().back().pos);
            const QString comp = x.value(QStringLiteral("sch.comp")).toString();
            c.designator = comp;
            c.pinnumber = x.value(QStringLiteral("sch.pinnumber")).toString();
            c.pinname = x.value(QStringLiteral("sch.pinname")).toString();
            if (!comp.isEmpty()) {
                ++nl.stats.pinsWithComponent;
                CompAcc& acc = comps[comp];
                acc.seen = true;
                ++acc.pinCount;
                if (acc.value.isEmpty())
                    acc.value = x.value(QStringLiteral("sch.compvalue")).toString();
                if (acc.footprint.isEmpty())
                    acc.footprint = x.value(QStringLiteral("sch.compfp")).toString();
                if (acc.libref.isEmpty())
                    acc.libref = x.value(QStringLiteral("sch.compref")).toString();
            }
            conds.push_back(std::move(c));
        } else if (role == QLatin1String("wire") || role == QLatin1String("bus")) {
            const auto* poly = dynamic_cast<const PolylineEntity*>(e);
            if (!poly || poly->vertices().size() < 2)
                continue;
            if (role == QLatin1String("wire"))
                ++nl.stats.wires;
            else
                ++nl.stats.buses;
            // A bus is drawn like a wire but carries members, not a net: it is
            // counted and shown, never used as a conductor.
            if (role == QLatin1String("bus"))
                continue;
            Cond c;
            c.id = e->id();
            for (const PolyVertex& v : poly->vertices())
                c.pts.push_back(v.pos);
            conds.push_back(std::move(c));
        } else if (role == QLatin1String("junction")) {
            const auto* circle = dynamic_cast<const CircleEntity*>(e);
            if (!circle)
                continue;
            ++nl.stats.junctions;
            junctions.push_back(circle->center());
        } else if (role == QLatin1String("busentry")) {
            ++nl.stats.busEntries;
        } else if (role == QLatin1String("netlabel") || role == QLatin1String("powerport")
                   || role == QLatin1String("port")) {
            const auto* text = dynamic_cast<const TextEntity*>(e);
            if (!text)
                continue;
            Anchor a;
            if (x.contains(QStringLiteral("sch.connx")))
                a.cands.push_back(Vec2d{x.value(QStringLiteral("sch.connx")).toDouble(),
                                        x.value(QStringLiteral("sch.conny")).toDouble()});
            else
                a.cands.push_back(Vec2d{0.0, 0.0});
            if (x.contains(QStringLiteral("sch.connx2")))
                a.cands.push_back(Vec2d{x.value(QStringLiteral("sch.connx2")).toDouble(),
                                        x.value(QStringLiteral("sch.conny2")).toDouble()});
            a.name = text->text().trimmed();
            if (role == QLatin1String("netlabel")) {
                ++nl.stats.labels;
                a.kind = 0;
                a.spelled = QStringLiteral("net label");
            } else if (role == QLatin1String("powerport")) {
                ++nl.stats.powerPorts;
                a.kind = 1;
                a.spelled = QStringLiteral("power port");
            } else {
                ++nl.stats.ports;
                a.kind = 2;
                a.spelled = QStringLiteral("port");
            }
            if (!a.name.isEmpty())
                anchors.push_back(std::move(a));
        } else if (role == QLatin1String("designator")) {
            const auto* text = dynamic_cast<const TextEntity*>(e);
            if (!text)
                continue;
            const QString ref = text->text().trimmed();
            if (ref.isEmpty())
                continue;
            CompAcc& acc = comps[ref];
            acc.seen = true;
            if (acc.value.isEmpty())
                acc.value = x.value(QStringLiteral("sch.compvalue")).toString();
            if (acc.footprint.isEmpty())
                acc.footprint = x.value(QStringLiteral("sch.compfp")).toString();
            if (acc.libref.isEmpty())
                acc.libref = x.value(QStringLiteral("sch.compref")).toString();
        }
    }
    (void)pinEntities;

    // ------------------------------------------------------------ geometry
    Dsu dsu;
    for (size_t i = 0; i < conds.size(); ++i)
        dsu.add();

    // Indices of conductors with a connection point exactly at p.
    const auto touching = [&conds](const Vec2d& p) {
        std::vector<int> out;
        for (size_t i = 0; i < conds.size(); ++i) {
            const Cond& c = conds[i];
            const size_t last = c.pin ? 1 : c.pts.size() - 1; // pins: tip only
            for (size_t k = 0; k <= last && k < c.pts.size(); ++k) {
                if (c.pin && k == 0)
                    continue; // pin body end is not a connection point
                if (samePoint(c.pts[k], p)) {
                    out.push_back(int(i));
                    break;
                }
            }
        }
        return out;
    };

    // Indices of wires whose segment contains p strictly between its ends.
    const auto passingThrough = [&conds](const Vec2d& p) {
        std::vector<int> out;
        for (size_t i = 0; i < conds.size(); ++i) {
            const Cond& c = conds[i];
            if (c.pin)
                continue;
            for (size_t k = 0; k + 1 < c.pts.size(); ++k) {
                double dist = 0.0, len = 0.0;
                const double t = projectOnSegment(p, c.pts[k], c.pts[k + 1], &dist, &len);
                if (dist > kEps || len <= 0.0)
                    continue;
                // Strictly interior: an endpoint hit is handled by `touching`.
                if (t * len > kEps && (1.0 - t) * len > kEps) {
                    out.push_back(int(i));
                    break;
                }
            }
        }
        return out;
    };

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
    for (const Cond& c : conds) {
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
            nl.warnings.append(QStringLiteral("%1 '%2' at %3 attaches to no wire")
                                   .arg(a.spelled, a.name, coord(a.cands.front())));
            continue;
        }
        const int first = joinAll(s, {});
        named.push_back({dsu.find(first), a.name, a.kind});
    }

    // Names join nodes: net labels and ports by name on this sheet, power
    // ports globally by name.
    {
        std::map<std::pair<int, QString>, int> byName;
        for (const NamedNode& n : named) {
            const int root = dsu.find(n.cond);
            const auto key = std::make_pair(n.kind, n.name);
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
            p.entity = conds[i].id;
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
            nl.orphans.push_back({p.designator, p.pin, p.name, conds[pinIdx.front()].pts.back()});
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

    for (auto& [root, net] : netsByRoot)
        nl.nets.push_back(std::move(net));

    std::sort(nl.nets.begin(), nl.nets.end(), [](const NetEntry& a, const NetEntry& b) {
        if (a.kind != b.kind)
            return a.kind < b.kind;
        return a.name < b.name;
    });

    std::sort(nl.orphans.begin(), nl.orphans.end(), [](const OrphanPin& a, const OrphanPin& b) {
        return a.designator == b.designator ? a.pin < b.pin : a.designator < b.designator;
    });

    // ----------------------------------------------------------- components
    for (const auto& [ref, acc] : comps) {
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
    stats.insert(QStringLiteral("orphan_pins"), int(nl.orphans.size()));
    root.insert(QStringLiteral("stats"), stats);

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
        QJsonArray pins;
        for (const NetPin& p : n.pins) {
            QJsonObject po;
            po.insert(QStringLiteral("designator"), p.designator);
            po.insert(QStringLiteral("pin"), p.pin);
            po.insert(QStringLiteral("name"), p.name);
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

    for (const NetEntry& n : nl.nets) {
        QStringList refs;
        for (const NetPin& p : n.pins)
            refs << (p.name.isEmpty() ? pinRef(p)
                                      : QStringLiteral("%1(%2)").arg(pinRef(p), p.name));
        out << QStringLiteral("net %1 kind=%2 pins=%3: %4")
                   .arg(n.name, n.kind)
                   .arg(n.pins.size())
                   .arg(refs.join(QLatin1Char(' ')));
    }
    for (const OrphanPin& p : nl.orphans)
        out << QStringLiteral("orphan-pin %1-%2(%3) at=%4")
                   .arg(p.designator.isEmpty() ? QStringLiteral("?") : p.designator,
                        p.pin, p.name, coord(p.tip));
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
