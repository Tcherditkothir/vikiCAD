#include "NetIndex.h"

#include <algorithm>

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonValue>
#include <QSet>

#include "doc/Entities.h"

namespace viki {
namespace pcb {
namespace {

// The two normalisations pcb/Connectivity.cpp applies, copied on purpose: the
// index must answer what NETLIST PCB answers, and a second opinion about
// designators is how two reports start to disagree.
QString normDesignator(const QString& s) { return s.trimmed().toUpper(); }

QString normPad(const QString& s)
{
    QString p = s.trimmed();
    int i = 0;
    while (i + 1 < p.size() && p.at(i) == QLatin1Char('0'))
        ++i;
    return i > 0 ? p.mid(i) : p;
}

bool isTextRole(const QString& role)
{
    return role == QLatin1String("designator") || role == QLatin1String("comment") ||
           role == QLatin1String("text");
}

// 0 pad, 1 track, 2 arc, 3 via, 4 fill, 5 region, -1 not an object on a net.
int categoryOfRole(const QString& role)
{
    if (role == QLatin1String("pad")) return 0;
    if (role == QLatin1String("track")) return 1;
    if (role == QLatin1String("arc")) return 2;
    if (role == QLatin1String("via")) return 3;
    if (role == QLatin1String("fill")) return 4;
    if (role == QLatin1String("region")) return 5;
    return -1;
}

int& counterFor(NetIndexEntry& e, int category)
{
    switch (category) {
    case 0: return e.pads;
    case 1: return e.tracks;
    case 2: return e.arcs;
    case 3: return e.vias;
    case 4: return e.fills;
    default: return e.regions;
    }
}

QString taggedValue(const QJsonObject& tags, const char* key)
{
    return tags.value(QLatin1String(key)).toString();
}

} // namespace

// ------------------------------------------------------------------ builders

NetIndexEntry& NetIndex::entryFor(const QString& net)
{
    NetIndexEntry& e = m_nets[net];
    e.name = net;
    m_orderDirty = true;
    return e;
}

void NetIndex::rebuild(const Document& doc)
{
    QElapsedTimer timer;
    timer.start();
    m_nets.clear();
    m_components.clear();
    m_members.clear();
    m_tagged.clear();
    m_unknownOnNet.clear();
    entities = pads = padsWithoutNet = copperObjects = copperWithoutNet = 0;
    unknownRoles = 0;
    m_orderDirty = true;

    for (const EntityId id : doc.drawOrder())
        readEntity(doc, id);

    m_revision = doc.revision();
    m_built = true;
    lastRebuildMicros = timer.nsecsElapsed() / 1000;
    lastSyncMicros = lastRebuildMicros;
    lastUpdateMicros = lastRebuildMicros;
    lastUpdateRescan = true;
    lastUpdateTouched = int(m_members.size());
}

bool NetIndex::sync(const Document& doc)
{
    QElapsedTimer timer;
    timer.start();
    if (!m_built) {
        rebuild(doc);
        return false;
    }
    const uint64_t now = doc.revision();
    if (now == m_revision) {
        // Nothing moved: record the CALL's cost only. The last real update is
        // still the one worth reporting.
        lastSyncMicros = timer.nsecsElapsed() / 1000;
        return true;
    }
    std::vector<EntityId> changed;
    if (!doc.entityChangesSince(m_revision, changed)) {
        // The journal cannot reach back that far: rescan, and say so. A delta
        // that guessed here would be a wrong tree that looks right.
        rebuild(doc);
        return false;
    }
    for (const EntityId id : changed) {
        dropEntity(id);      // whatever it contributed, by id alone
        readEntity(doc, id); // and what it contributes now
    }
    m_revision = now;
    lastSyncMicros = timer.nsecsElapsed() / 1000;
    lastUpdateMicros = lastSyncMicros;
    lastUpdateTouched = int(changed.size());
    lastUpdateRescan = false;
    return true;
}

void NetIndex::readEntity(const Document& doc, EntityId id)
{
    const Entity* e = doc.entity(id);
    if (!e)
        return;
    const QJsonObject& tags = e->extra();
    const QString role = taggedValue(tags, "pcb.role");
    if (role.isEmpty())
        return; // not a board object: no contribution, no member
    const QString net = taggedValue(tags, "pcb.net");

    Member m;
    m.net = net;
    m.role = role;
    m.component = taggedValue(tags, "pcb.comp");
    ++entities;
    if (!net.isEmpty())
        ++m_tagged[net];

    if (role == QLatin1String("pad")) {
        ++pads;
        m.isPad = true;
        m.pad = taggedValue(tags, "pcb.pad");
        const QString designator = normDesignator(m.component);
        const QString number = normPad(m.pad);
        m.padRef = designator.isEmpty() && number.isEmpty()
                       ? QStringLiteral("(unattached)")
                       : designator.isEmpty() ? number
                                              : designator + QLatin1Char('.') + number;
        if (net.isEmpty()) {
            ++padsWithoutNet;
        } else {
            m.category = 0;
            NetIndexEntry& n = entryFor(net);
            ++n.pads;
            n.padRefs << m.padRef;
            std::sort(n.padRefs.begin(), n.padRefs.end()); // padRef text sorts like PadRef
            m.onNetObject = true;
        }
    } else if (isTextRole(role) || role == QLatin1String("region_hole")) {
        // Tagged, never copper: a pour's holes belong to their region and a
        // silkscreen word is not a conductor (Connectivity states both rules).
        m.textOrHole = true;
    } else if (net.isEmpty()) {
        ++copperWithoutNet;
        m.copperWithoutNet = true;
    } else {
        ++copperObjects;
        m.copper = true;
        m.category = categoryOfRole(role);
        NetIndexEntry& n = entryFor(net);
        if (m.category >= 0) {
            ++counterFor(n, m.category);
            m.onNetObject = true;
        } else {
            // An unknown role that carries a net: Connectivity creates the net
            // row and counts nothing in it. Mirrored, and counted so the row can
            // be dropped when its last unknown-role object goes.
            ++unknownRoles;
            ++m_unknownOnNet[net];
            m.unknownOnNet = true;
        }
        (void)n;
    }

    if (m.onNetObject) {
        NetObjectRef ref;
        ref.id = id;
        ref.role = role;
        if (const QJsonValue l = tags.value(QStringLiteral("pcb.layer")); l.isDouble())
            ref.layerNumber = l.toInt();
        if (const Layer* layer = doc.layer(e->layerId()))
            ref.layer = layer->name;
        ref.pad = m.isPad ? m.pad : QString();
        ref.component = m.isPad ? m.component : QString();
        ref.bounds = doc.entityBounds(*e);
        NetIndexEntry& n = m_nets[net];
        // Ascending id, so the SAME content has the SAME digest whichever path
        // produced it (full build or delta). That is what makes the live path
        // provable instead of merely plausible.
        auto at = std::lower_bound(
            n.objects.begin(), n.objects.end(), id,
            [](const NetObjectRef& r, EntityId v) { return r.id < v; });
        n.objects.insert(at, std::move(ref));
        m_orderDirty = true;
    }

    if (!m.component.isEmpty()) {
        ComponentIndexEntry& c = m_components[m.component];
        c.designator = m.component;
        c.ids.push_back(id);
        std::sort(c.ids.begin(), c.ids.end());
        if (m.isPad) {
            // De-duplicated, like inspectComponent: S5M0PCBA1 carries TWO
            // components named C118, and the pad NAMES of one designator are a
            // set even when two footprints share it.
            if (!m.pad.isEmpty() && !c.pads.contains(m.pad))
                c.pads << m.pad;
            c.pads.sort();
            if (!net.isEmpty() && !c.nets.contains(net))
                c.nets << net;
            c.nets.sort(Qt::CaseInsensitive);
        }
        m_orderDirty = true;
    }

    m_members.insert(id, m);
}

void NetIndex::dropEntity(EntityId id)
{
    const auto it = m_members.find(id);
    if (it == m_members.end())
        return;
    const Member m = it.value();
    m_members.erase(it);

    --entities;
    if (m.isPad)
        --pads;
    if (!m.net.isEmpty()) {
        const auto t = m_tagged.find(m.net);
        if (t != m_tagged.end() && --t.value() <= 0)
            m_tagged.erase(t);
    }
    if (m.isPad && m.net.isEmpty())
        --padsWithoutNet;
    if (m.copper)
        --copperObjects;
    if (m.copperWithoutNet)
        --copperWithoutNet;
    if (m.unknownOnNet)
        --unknownRoles;

    // --- the net's own rows
    if (!m.net.isEmpty()) {
        const auto nIt = m_nets.find(m.net);
        if (nIt != m_nets.end()) {
            NetIndexEntry& n = nIt->second;
            if (m.category >= 0)
                --counterFor(n, m.category);
            if (m.unknownOnNet) {
                const auto u = m_unknownOnNet.find(m.net);
                if (u != m_unknownOnNet.end() && --u.value() <= 0)
                    m_unknownOnNet.erase(u);
            }
            if (!m.padRef.isEmpty()) {
                const int at = n.padRefs.indexOf(m.padRef);
                if (at >= 0)
                    n.padRefs.removeAt(at); // one occurrence: duplicates are real
            }
            if (m.onNetObject) {
                n.objects.erase(std::remove_if(n.objects.begin(), n.objects.end(),
                                               [id](const NetObjectRef& r) {
                                                   return r.id == id;
                                               }),
                                n.objects.end());
            }
            if (n.pads == 0 && n.copper() == 0 && m_unknownOnNet.value(m.net) == 0 &&
                n.objects.empty())
                m_nets.erase(nIt); // Connectivity only creates a net it can point at
            m_orderDirty = true;
        }
    }

    // --- the component's own rows
    if (!m.component.isEmpty()) {
        const auto cIt = m_components.find(m.component);
        if (cIt != m_components.end()) {
            ComponentIndexEntry& c = cIt->second;
            c.ids.erase(std::remove(c.ids.begin(), c.ids.end(), id), c.ids.end());
            if (m.isPad) {
                const int at = c.pads.indexOf(m.pad);
                if (at >= 0)
                    c.pads.removeAt(at);
                // The net list is recomputed from the pads that remain: a net an
                // outgoing pad shared with another pad must not disappear.
                c.nets.clear();
                for (const EntityId other : c.ids) {
                    const auto o = m_members.constFind(other);
                    if (o == m_members.constEnd() || !o->isPad || o->net.isEmpty())
                        continue;
                    if (!c.nets.contains(o->net))
                        c.nets << o->net;
                }
                c.nets.sort(Qt::CaseInsensitive);
            }
            if (c.ids.empty())
                m_components.erase(cIt);
            m_orderDirty = true;
        }
    }
}

void NetIndex::ensureOrders() const
{
    if (!m_orderDirty)
        return;
    m_netOrder.clear();
    m_netOrder.reserve(m_nets.size());
    for (const auto& kv : m_nets) {
        NetIndexEntry e = kv.second;
        e.tagged = m_tagged.value(kv.first);
        // The distinct designators with a pad on this net, derived from the
        // object list (the pad refs alone are lossy for unattached pads).
        QSet<QString> comps;
        QStringList ordered;
        for (const NetObjectRef& o : e.objects) {
            if (o.role != QLatin1String("pad") || o.component.isEmpty())
                continue;
            if (comps.contains(o.component))
                continue;
            comps.insert(o.component);
            ordered << o.component;
        }
        ordered.sort(Qt::CaseInsensitive);
        e.components = ordered;
        m_netOrder.push_back(std::move(e));
    }
    m_compOrder.clear();
    m_compOrder.reserve(m_components.size());
    for (const auto& kv : m_components)
        m_compOrder.push_back(kv.second);
    m_orderDirty = false;
}

// ------------------------------------------------------------------- queries

const std::vector<NetIndexEntry>& NetIndex::nets() const
{
    ensureOrders();
    return m_netOrder;
}

const std::vector<ComponentIndexEntry>& NetIndex::components() const
{
    ensureOrders();
    return m_compOrder;
}

const NetIndexEntry* NetIndex::net(const QString& name) const
{
    const std::vector<NetIndexEntry>& all = nets(); // ensures the order is fresh
    for (const NetIndexEntry& e : all)
        if (e.name == name)
            return &e;
    return nullptr;
}

QString NetIndex::netOf(EntityId id) const
{
    const auto it = m_members.constFind(id);
    return it == m_members.constEnd() ? QString() : it->net;
}

QStringList NetIndex::netsOfComponent(const QString& designator) const
{
    const auto it = m_components.find(designator);
    return it == m_components.end() ? QStringList() : it->second.nets;
}

const ComponentIndexEntry* NetIndex::component(const QString& designator) const
{
    for (const ComponentIndexEntry& c : components())
        if (c.designator == designator)
            return &c;
    return nullptr;
}

QStringList NetIndex::netNames() const
{
    QStringList out;
    for (const NetIndexEntry& e : nets())
        if (!e.name.isEmpty())
            out << e.name;
    out.sort(Qt::CaseInsensitive); // what netNames() in pcb/Inspect.cpp answers
    return out;
}

QStringList NetIndex::componentDesignators() const
{
    QStringList out;
    for (const ComponentIndexEntry& c : components())
        out << c.designator;
    out.sort(Qt::CaseInsensitive);
    return out;
}

std::vector<NetObjectRef> NetIndex::objectsOfNet(const QString& name) const
{
    const NetIndexEntry* e = net(name);
    return e ? e->objects : std::vector<NetObjectRef>{};
}

QString NetIndex::digest() const
{
    QStringList lines;
    for (const NetIndexEntry& n : nets()) {
        QStringList ids;
        for (const NetObjectRef& o : n.objects)
            ids << QString::number(qlonglong(o.id));
        lines << QStringLiteral("net|%1|%2|%3|%4|%5|%6|%7|%8|%9|%10|%11")
                     .arg(n.name).arg(n.pads).arg(n.tracks).arg(n.arcs).arg(n.vias)
                     .arg(n.fills).arg(n.regions).arg(n.tagged)
                     .arg(n.padRefs.join(QLatin1Char(' ')),
                          n.components.join(QLatin1Char(' ')),
                          ids.join(QLatin1Char(' ')));
    }
    for (const ComponentIndexEntry& c : components()) {
        QStringList ids;
        for (const EntityId id : c.ids)
            ids << QString::number(qlonglong(id));
        lines << QStringLiteral("comp|%1|%2|%3|%4")
                     .arg(c.designator, c.pads.join(QLatin1Char(' ')),
                          c.nets.join(QLatin1Char(' ')), ids.join(QLatin1Char(' ')));
    }
    return QStringLiteral("sha256:") +
           QString::fromLatin1(QCryptographicHash::hash(lines.join(QLatin1Char('\n')).toUtf8(),
                                                        QCryptographicHash::Sha256).toHex());
}

QJsonObject NetIndex::toJson() const
{
    QJsonArray netRows;
    for (const NetIndexEntry& n : nets()) {
        QJsonArray ids;
        for (const NetObjectRef& o : n.objects)
            ids.append(qint64(o.id));
        netRows.append(QJsonObject{
            {QStringLiteral("name"), n.name},
            {QStringLiteral("pads"), n.pads},
            {QStringLiteral("objects"), int(n.objects.size())},
            {QStringLiteral("copper"), n.copper()},
            {QStringLiteral("tracks"), n.tracks},
            {QStringLiteral("arcs"), n.arcs},
            {QStringLiteral("vias"), n.vias},
            {QStringLiteral("fills"), n.fills},
            {QStringLiteral("regions"), n.regions},
            {QStringLiteral("tagged"), n.tagged},
            {QStringLiteral("padRefs"), QJsonArray::fromStringList(n.padRefs)},
            {QStringLiteral("components"), QJsonArray::fromStringList(n.components)},
            {QStringLiteral("ids"), ids},
        });
    }
    QJsonArray compRows;
    for (const ComponentIndexEntry& c : components()) {
        QJsonArray ids;
        for (const EntityId id : c.ids)
            ids.append(qint64(id));
        compRows.append(QJsonObject{
            {QStringLiteral("designator"), c.designator},
            {QStringLiteral("pads"), QJsonArray::fromStringList(c.pads)},
            {QStringLiteral("nets"), QJsonArray::fromStringList(c.nets)},
            {QStringLiteral("ids"), ids},
        });
    }
    return QJsonObject{
        {QStringLiteral("nets"), netRows},
        {QStringLiteral("components"), compRows},
        {QStringLiteral("netCount"), int(nets().size())},
        {QStringLiteral("componentCount"), int(components().size())},
        {QStringLiteral("entities"), entities},
        {QStringLiteral("pads"), pads},
        {QStringLiteral("padsWithoutNet"), padsWithoutNet},
        {QStringLiteral("copperObjects"), copperObjects},
        {QStringLiteral("copperWithoutNet"), copperWithoutNet},
        {QStringLiteral("unknownRoles"), unknownRoles},
        {QStringLiteral("digest"), digest()},
        {QStringLiteral("live"), QJsonObject{
             {QStringLiteral("revision"), qint64(m_revision)},
             {QStringLiteral("lastMicros"), double(lastSyncMicros)},
             {QStringLiteral("updateMicros"), double(lastUpdateMicros)},
             {QStringLiteral("lastTouched"), lastUpdateTouched},
             {QStringLiteral("lastRescan"), lastUpdateRescan},
             {QStringLiteral("rebuildMicros"), double(lastRebuildMicros)},
         }},
    };
}

} // namespace pcb
} // namespace viki
