#include "sch/Geometry.h"

#include <algorithm>
#include <cmath>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"

namespace viki {
namespace sch {
namespace {

bool hasTypedPin(const BlockDef& def)
{
    return std::any_of(def.entities.begin(), def.entities.end(), [](const auto& e) {
        return dynamic_cast<const PolylineEntity*>(e.get())
               && e->extra().value(QStringLiteral("sch.role")).toString()
                      == QLatin1String("pin");
    });
}

// A block reference whose definition carries `sch.role="pin"` entities is a
// SYMBOL: its pins are the part's electrical interface, so they are flattened
// here through the insert transform (position · rotation · mirror), exactly as
// the renderer expands the block. The clones live only as long as the set —
// nothing is written to the document.
void flattenSymbol(const Document& doc, const InsertEntity& ins, ConductorSet& set)
{
    const BlockDef* def = doc.blockByName(ins.blockName);
    if (!def || !hasTypedPin(*def))
        return; // an ordinary block (title block, pad flash): not a part

    const Xform2d xf = ins.insertXform(def->basePoint);
    const QString designator = ins.attributes.value(QStringLiteral("DESIGNATOR")).toString();
    ++set.counts.symbols;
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
        ++set.counts.symbolPins;
        set.keepAlive.push_back(std::move(ghost));
    }
}

void componentData(ComponentAcc& acc, const QJsonObject& x)
{
    acc.seen = true;
    if (acc.value.isEmpty())
        acc.value = x.value(QStringLiteral("sch.compvalue")).toString();
    if (acc.footprint.isEmpty())
        acc.footprint = x.value(QStringLiteral("sch.compfp")).toString();
    if (acc.libref.isEmpty())
        acc.libref = x.value(QStringLiteral("sch.compref")).toString();
}

} // namespace

bool samePoint(const Vec2d& a, const Vec2d& b, double tol)
{
    return std::abs(a.x - b.x) < tol && std::abs(a.y - b.y) < tol;
}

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

ConductorSet gatherConductors(const Document& doc)
{
    ConductorSet set;

    std::vector<const Entity*> work;
    work.reserve(doc.drawOrder().size());
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        ++set.counts.entities;
        if (const auto* ins = dynamic_cast<const InsertEntity*>(e)) {
            flattenSymbol(doc, *ins, set);
            continue;
        }
        work.push_back(e);
    }
    // Flattened symbol pins join the walk after the document entities, so a pin
    // and a wire drawn at the same point meet in the geometry below.
    for (const auto& ghost : set.keepAlive)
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
            ++set.counts.pins;
            Conductor c;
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
                ++set.counts.pinsWithComponent;
                componentData(set.components[comp], x);
                ++set.components[comp].pinCount;
            }
            set.conductors.push_back(std::move(c));
        } else if (role == QLatin1String("wire") || role == QLatin1String("bus")) {
            const auto* poly = dynamic_cast<const PolylineEntity*>(e);
            if (!poly || poly->vertices().size() < 2)
                continue;
            if (role == QLatin1String("wire"))
                ++set.counts.wires;
            else
                ++set.counts.buses;
            // A bus is drawn like a wire but carries members, not a net: it is
            // counted and shown, never used as a conductor.
            if (role == QLatin1String("bus"))
                continue;
            Conductor c;
            c.id = e->id();
            for (const PolyVertex& v : poly->vertices())
                c.pts.push_back(v.pos);
            set.conductors.push_back(std::move(c));
        } else if (role == QLatin1String("junction")) {
            const auto* circle = dynamic_cast<const CircleEntity*>(e);
            if (!circle)
                continue;
            ++set.counts.junctions;
            set.junctions.push_back(circle->center());
        } else if (role == QLatin1String("busentry")) {
            ++set.counts.busEntries;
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
                ++set.counts.labels;
                a.kind = 0;
                a.spelled = QStringLiteral("net label");
            } else if (role == QLatin1String("powerport")) {
                ++set.counts.powerPorts;
                a.kind = 1;
                a.spelled = QStringLiteral("power port");
            } else {
                ++set.counts.ports;
                a.kind = 2;
                a.spelled = QStringLiteral("port");
            }
            if (!a.name.isEmpty())
                set.anchors.push_back(std::move(a));
        } else if (role == QLatin1String("sheetsymbol")) {
            ++set.counts.sheetSymbols;
        } else if (role == QLatin1String("sheetentry")) {
            ++set.counts.sheetEntries;
        } else if (role == QLatin1String("designator")) {
            const auto* text = dynamic_cast<const TextEntity*>(e);
            if (!text)
                continue;
            const QString ref = text->text().trimmed();
            if (ref.isEmpty())
                continue;
            componentData(set.components[ref], x);
        }
    }
    return set;
}

std::vector<int> conductorsAt(const ConductorSet& set, const Vec2d& p)
{
    std::vector<int> out;
    for (size_t i = 0; i < set.conductors.size(); ++i) {
        const Conductor& c = set.conductors[i];
        const size_t last = c.pin ? 1 : c.pts.size() - 1; // pins: tip only
        for (size_t k = 0; k <= last && k < c.pts.size(); ++k) {
            if (c.pin && k == 0)
                continue; // a pin body end is not a connection point
            if (samePoint(c.pts[k], p)) {
                out.push_back(int(i));
                break;
            }
        }
    }
    return out;
}

std::vector<int> wiresThrough(const ConductorSet& set, const Vec2d& p)
{
    std::vector<int> out;
    for (size_t i = 0; i < set.conductors.size(); ++i) {
        const Conductor& c = set.conductors[i];
        if (c.pin)
            continue;
        for (size_t k = 0; k + 1 < c.pts.size(); ++k) {
            double dist = 0.0, len = 0.0;
            const double t = projectOnSegment(p, c.pts[k], c.pts[k + 1], &dist, &len);
            if (dist > kCoincidentTol || len <= 0.0)
                continue;
            // Strictly interior: an endpoint hit is handled by conductorsAt().
            if (t * len > kCoincidentTol && (1.0 - t) * len > kCoincidentTol) {
                out.push_back(int(i));
                break;
            }
        }
    }
    return out;
}

} // namespace sch
} // namespace viki
