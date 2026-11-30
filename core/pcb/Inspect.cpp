#include "Inspect.h"

#include <algorithm>
#include <cmath>

#include <QJsonArray>

#include "pcb/Connectivity.h"
#include "pcb/ObjectTypes.h"

namespace viki {
namespace pcb {
namespace {

QString tagged(const QJsonObject& tags, const char* key)
{
    return tags.value(QLatin1String(key)).toString();
}

// The layer's paint rank: the same number the renderer sorts by, so "which
// object is on top" has exactly one answer in this program.
int rankOfLayer(const Document& doc, LayerId id)
{
    const Layer* l = doc.layer(id);
    return l ? l->rank : 0;
}

} // namespace

bool isBoard(const Document& doc)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().contains(QStringLiteral("pcb.role")))
            return true;
    }
    return false;
}

// ------------------------------------------------------------------ object

QString ObjectInfo::boundsText() const
{
    if (!bounds.isValid())
        return QStringLiteral("—");
    return QStringLiteral("x %1..%2 · y %3..%4 (%5 × %6 mm)")
        .arg(bounds.min.x, 0, 'f', 4)
        .arg(bounds.max.x, 0, 'f', 4)
        .arg(bounds.min.y, 0, 'f', 4)
        .arg(bounds.max.y, 0, 'f', 4)
        .arg(bounds.width(), 0, 'f', 3)
        .arg(bounds.height(), 0, 'f', 3);
}

QString ObjectInfo::summary() const
{
    if (!valid)
        return QStringLiteral("—");
    QStringList parts;
    QString what = role.isEmpty() ? type : role;
    if (!pad.isEmpty())
        what += QLatin1Char(' ') + pad;
    parts << what;
    if (!layerName.isEmpty())
        parts << layerName;
    parts << (net.isEmpty() ? QStringLiteral("no net")
                            : QStringLiteral("net %1").arg(net));
    if (!component.isEmpty()) {
        parts << (pad.isEmpty() ? component
                                : QStringLiteral("%1.%2").arg(component, pad));
    }
    if (role == QLatin1String("text") || role == QLatin1String("designator") ||
        role == QLatin1String("comment")) {
        if (!text.isEmpty())
            parts << QStringLiteral("\"%1\"").arg(text);
    }
    return parts.join(QStringLiteral(" · "));
}

ObjectInfo inspectObject(const Document& doc, EntityId id)
{
    ObjectInfo o;
    o.id = id;
    const Entity* e = doc.entity(id);
    if (!e)
        return o;
    o.valid = true;
    o.type = QLatin1String(e->typeName());
    o.tags = e->extra();
    o.role = tagged(o.tags, "pcb.role");
    o.net = tagged(o.tags, "pcb.net");
    o.component = tagged(o.tags, "pcb.comp");
    o.pad = tagged(o.tags, "pcb.pad");
    o.text = tagged(o.tags, "pcb.text");
    const QJsonValue layerNumber = o.tags.value(QStringLiteral("pcb.layer"));
    if (layerNumber.isDouble())
        o.layerNumber = layerNumber.toInt();
    if (const Layer* l = doc.layer(e->layerId())) {
        o.layerName = l->name;
        o.layerRank = l->rank;
    }
    o.bounds = doc.entityBounds(*e);
    return o;
}

// --------------------------------------------------------------------- net

QString NetInfo::summary() const
{
    if (!valid)
        return QStringLiteral("no net named '%1'").arg(name);
    return QStringLiteral("%1 pad(s) · %2 copper object(s) (t%3 a%4 v%5 f%6 r%7)")
        .arg(pads)
        .arg(copper())
        .arg(tracks)
        .arg(arcs)
        .arg(vias)
        .arg(fills)
        .arg(regions);
}

NetInfo inspectNet(const Document& doc, const QString& name)
{
    NetInfo n;
    n.name = name;
    // The counts and the pad list are the ones NETLIST PCB prints: one
    // implementation (Connectivity), not a second opinion.
    const Connectivity c = buildConnectivity(doc);
    for (const NetNode& node : c.nets) {
        if (node.name.compare(name, Qt::CaseSensitive) != 0)
            continue;
        n.valid = true;
        n.pads = int(node.pads.size());
        n.tracks = node.tracks;
        n.arcs = node.arcs;
        n.vias = node.vias;
        n.fills = node.fills;
        n.regions = node.regions;
        for (const PadRef& p : node.pads) {
            if (p.designator.isEmpty() && p.pad.isEmpty())
                n.padRefs << QStringLiteral("(unattached)");
            else if (p.designator.isEmpty())
                n.padRefs << p.pad;
            else
                n.padRefs << QStringLiteral("%1.%2").arg(p.designator, p.pad);
        }
        break;
    }
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(QStringLiteral("pcb.net")).toString() != name)
            continue;
        n.valid = true; // tagged, so the net exists even if the pass counted 0
        ++n.tagged;
        const QString role = tagged(e->extra(), "pcb.role");
        const bool onNet = role == QLatin1String("pad") ||
                           role == QLatin1String("track") ||
                           role == QLatin1String("arc") || role == QLatin1String("via") ||
                           role == QLatin1String("fill") ||
                           role == QLatin1String("region");
        if (onNet)
            n.ids.push_back(id);
    }
    return n;
}

QStringList netNames(const Document& doc)
{
    QStringList out;
    const Connectivity c = buildConnectivity(doc);
    for (const NetNode& n : c.nets)
        if (!n.name.isEmpty())
            out << n.name;
    out.sort(Qt::CaseInsensitive);
    return out;
}

// --------------------------------------------------------------- component

QString ComponentInfo::summary() const
{
    if (!valid)
        return QStringLiteral("no component '%1'").arg(designator);
    return QStringLiteral("%1 · %2 · %3 pad(s)")
        .arg(designator,
             footprint.isEmpty() ? QStringLiteral("footprint unknown") : footprint)
        .arg(padNames.size());
}

namespace {

// The importer's component table: {"version":1,"components":[{"designator",
// "pattern","layer","altiumLayer","x","y","rotation"}]}. Parsed leniently — a
// document without the table answers "footprint unknown", it does not fail.
QJsonObject componentRow(const Document& doc, const QString& designator)
{
    if (!doc.hasPcbComponents())
        return {};
    const QJsonArray rows =
        doc.pcbComponents().value(QStringLiteral("components")).toArray();
    for (const QJsonValue& v : rows) {
        const QJsonObject row = v.toObject();
        if (row.value(QStringLiteral("designator")).toString().compare(
                designator, Qt::CaseSensitive) == 0)
            return row;
    }
    return {};
}

} // namespace

ComponentInfo inspectComponent(const Document& doc, const QString& designator)
{
    ComponentInfo c;
    c.designator = designator;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& tags = e->extra();
        if (tags.value(QStringLiteral("pcb.comp")).toString() != designator)
            continue;
        c.valid = true;
        c.ids.push_back(id);
        const QString role = tagged(tags, "pcb.role");
        if (role == QLatin1String("pad")) {
            const QString pad = tagged(tags, "pcb.pad");
            if (!pad.isEmpty() && !c.padNames.contains(pad))
                c.padNames << pad;
            const QString net = tagged(tags, "pcb.net");
            if (!net.isEmpty() && !c.nets.contains(net))
                c.nets << net;
        }
    }
    if (!c.valid)
        return c;
    c.padNames.sort();
    c.nets.sort(Qt::CaseInsensitive);
    // The footprint comes from the document's component table (Components6 in
    // the .PcbDoc): the entity tags never carried it.
    const QJsonObject row = componentRow(doc, designator);
    if (!row.isEmpty()) {
        c.footprint = row.value(QStringLiteral("pattern")).toString();
        c.layer = row.value(QStringLiteral("layer")).toString();
        const QJsonValue altium = row.value(QStringLiteral("altiumLayer"));
        if (altium.isDouble())
            c.altiumLayer = altium.toInt();
        c.x = row.value(QStringLiteral("x")).toDouble();
        c.y = row.value(QStringLiteral("y")).toDouble();
        c.rotationDeg = row.value(QStringLiteral("rotation")).toDouble();
    }
    return c;
}

QStringList componentDesignators(const Document& doc)
{
    QStringList out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString ref = e->extra().value(QStringLiteral("pcb.comp")).toString();
        if (!ref.isEmpty() && !out.contains(ref))
            out << ref;
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

// ------------------------------------------------------------ serializers

QStringList inspectToText(const ObjectInfo& o)
{
    if (!o.valid)
        return {QStringLiteral("PCBINSPECT: no object with id %1").arg(o.id)};
    QStringList out;
    out << QStringLiteral("object %1 — %2").arg(o.id).arg(o.summary());
    out << QStringLiteral("  type        %1").arg(o.type);
    out << QStringLiteral("  role        %1")
               .arg(o.role.isEmpty() ? QStringLiteral("—") : o.role);
    out << QStringLiteral("  layer       %1%2%3")
               .arg(o.layerName.isEmpty() ? QStringLiteral("—") : o.layerName)
               .arg(o.layerNumber >= 0
                        ? QStringLiteral(" (Altium layer %1)").arg(o.layerNumber)
                        : QString())
               .arg(QStringLiteral(", rank %1").arg(o.layerRank));
    out << QStringLiteral("  net         %1")
               .arg(o.net.isEmpty() ? QStringLiteral("—") : o.net);
    out << QStringLiteral("  component   %1")
               .arg(o.component.isEmpty() ? QStringLiteral("—") : o.component);
    if (!o.pad.isEmpty())
        out << QStringLiteral("  pad         %1").arg(o.pad);
    if (!o.text.isEmpty())
        out << QStringLiteral("  text        %1").arg(o.text);
    out << QStringLiteral("  bounds      %1").arg(o.boundsText());
    if (!o.tags.isEmpty()) {
        QStringList tags;
        for (auto it = o.tags.begin(); it != o.tags.end(); ++it) {
            const QJsonValue v = it.value();
            const QString text = v.isDouble() ? QString::number(v.toDouble(), 'g', 12)
                                 : v.isBool() ? (v.toBool() ? QStringLiteral("true")
                                                            : QStringLiteral("false"))
                                              : v.toString();
            tags << QStringLiteral("%1=%2").arg(it.key(), text);
        }
        out << QStringLiteral("  tags        %1").arg(tags.join(QLatin1Char(' ')));
    }
    return out;
}

QStringList inspectToText(const NetInfo& n)
{
    if (!n.valid)
        return {QStringLiteral("PCBINSPECT: no net named '%1'").arg(n.name)};
    QStringList out;
    out << QStringLiteral("net %1 — %2").arg(n.name, n.summary());
    if (!n.padRefs.isEmpty())
        out << QStringLiteral("  pads        %1").arg(n.padRefs.join(QLatin1Char(' ')));
    out << QStringLiteral("  objects     %1 on the net").arg(n.ids.size());
    if (n.tagged > int(n.ids.size()))
        out << QStringLiteral("  tagged      %1 entit(ies) carry pcb.net=%2 (the rest are "
                              "region holes and silkscreen, not objects ON the net)")
                   .arg(n.tagged)
                   .arg(n.name);
    return out;
}

QStringList inspectToText(const ComponentInfo& c)
{
    if (!c.valid)
        return {QStringLiteral("PCBINSPECT: no component '%1'").arg(c.designator)};
    QStringList out;
    out << QStringLiteral("component %1").arg(c.designator);
    out << QStringLiteral("  footprint   %1")
               .arg(c.footprint.isEmpty() ? QStringLiteral("unknown (no component table "
                                                           "in this document)")
                                          : c.footprint);
    out << QStringLiteral("  layer       %1")
               .arg(c.layer.isEmpty() ? QStringLiteral("—") : c.layer);
    if (!c.layer.isEmpty())
        out << QStringLiteral("  origin      x %1 · y %2 · rotation %3°")
                   .arg(c.x, 0, 'f', 4)
                   .arg(c.y, 0, 'f', 4)
                   .arg(c.rotationDeg, 0, 'f', 2);
    out << QStringLiteral("  pads        %1%2")
               .arg(c.padNames.size())
               .arg(c.padNames.isEmpty()
                        ? QString()
                        : QStringLiteral(" (%1)").arg(c.padNames.join(QLatin1Char(' '))));
    out << QStringLiteral("  nets        %1")
               .arg(c.nets.isEmpty() ? QStringLiteral("—")
                                     : c.nets.join(QLatin1String(", ")));
    out << QStringLiteral("  objects     %1 tagged entit(ies)").arg(c.ids.size());
    return out;
}

QJsonObject inspectToJson(const ObjectInfo& o)
{
    QJsonObject j{
        {QStringLiteral("id"), qint64(o.id)},
        {QStringLiteral("valid"), o.valid},
        {QStringLiteral("type"), o.type},
        {QStringLiteral("role"), o.role},
        {QStringLiteral("layer"), o.layerName},
        {QStringLiteral("layerNumber"), o.layerNumber},
        {QStringLiteral("layerRank"), o.layerRank},
        {QStringLiteral("net"), o.net},
        {QStringLiteral("component"), o.component},
        {QStringLiteral("pad"), o.pad},
        {QStringLiteral("text"), o.text},
        {QStringLiteral("summary"), o.summary()},
        {QStringLiteral("tags"), o.tags},
    };
    if (o.bounds.isValid())
        j[QStringLiteral("bounds")] = QJsonArray{o.bounds.min.x, o.bounds.min.y,
                                                 o.bounds.max.x, o.bounds.max.y};
    return j;
}

QJsonObject inspectToJson(const NetInfo& n)
{
    QJsonArray ids;
    for (const EntityId id : n.ids)
        ids.append(qint64(id));
    return QJsonObject{
        {QStringLiteral("name"), n.name},
        {QStringLiteral("valid"), n.valid},
        {QStringLiteral("pads"), n.pads},
        {QStringLiteral("copper"), n.copper()},
        {QStringLiteral("tracks"), n.tracks},
        {QStringLiteral("arcs"), n.arcs},
        {QStringLiteral("vias"), n.vias},
        {QStringLiteral("fills"), n.fills},
        {QStringLiteral("regions"), n.regions},
        {QStringLiteral("padRefs"), QJsonArray::fromStringList(n.padRefs)},
        {QStringLiteral("ids"), ids},
        {QStringLiteral("tagged"), n.tagged},
        {QStringLiteral("summary"), n.summary()},
    };
}

QJsonObject inspectToJson(const ComponentInfo& c)
{
    QJsonArray ids;
    for (const EntityId id : c.ids)
        ids.append(qint64(id));
    return QJsonObject{
        {QStringLiteral("designator"), c.designator},
        {QStringLiteral("valid"), c.valid},
        {QStringLiteral("footprint"), c.footprint},
        {QStringLiteral("layer"), c.layer},
        {QStringLiteral("altiumLayer"), c.altiumLayer},
        {QStringLiteral("x"), c.x},
        {QStringLiteral("y"), c.y},
        {QStringLiteral("rotation"), c.rotationDeg},
        {QStringLiteral("pads"), QJsonArray::fromStringList(c.padNames)},
        {QStringLiteral("nets"), QJsonArray::fromStringList(c.nets)},
        {QStringLiteral("ids"), ids},
        {QStringLiteral("summary"), c.summary()},
    };
}

} // namespace pcb
} // namespace viki
