#include "Connectivity.h"

#include <algorithm>
#include <map>
#include <set>

#include <QJsonArray>

#include "doc/Annotations.h"
#include "doc/Entities.h"

namespace viki {
namespace pcb {
namespace {

QString normDesignator(const QString& s) { return s.trimmed().toUpper(); }

QString normPad(const QString& s)
{
    QString p = s.trimmed();
    int i = 0;
    while (i + 1 < p.size() && p.at(i) == QLatin1Char('0'))
        ++i;
    return i > 0 ? p.mid(i) : p;
}

PadRef padRef(const QString& designator, const QString& pad)
{
    return PadRef{normDesignator(designator), normPad(pad)};
}

QString padText(const PadRef& p) { return p.designator + QLatin1Char('.') + p.pad; }

std::set<QString> padSet(const std::vector<PadRef>& pads)
{
    std::set<QString> out;
    for (const PadRef& p : pads)
        out.insert(padText(p));
    return out;
}

QStringList toList(const std::set<QString>& s)
{
    QStringList out;
    for (const QString& v : s)
        out.append(v);
    return out;
}

} // namespace

Connectivity buildConnectivity(const Document& doc)
{
    Connectivity c;
    std::map<QString, NetNode> byName;

    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (role.isEmpty())
            continue;
        ++c.entities;
        const QString net = x.value(QStringLiteral("pcb.net")).toString();

        if (role == QLatin1String("pad")) {
            ++c.pads;
            if (net.isEmpty()) {
                ++c.padsWithoutNet;
                continue;
            }
            NetNode& n = byName[net];
            n.name = net;
            n.pads.push_back(padRef(x.value(QStringLiteral("pcb.comp")).toString(),
                                    x.value(QStringLiteral("pcb.pad")).toString()));
            continue;
        }
        // Board text is not a conductor: the importer tags designators, comments
        // and free texts alike (pcb.role = the kind), and none of them is copper.
        if (role == QLatin1String("designator") || role == QLatin1String("comment")
            || role == QLatin1String("text"))
            continue;

        // A pour's holes are drawn as their own rings but belong to the region
        // that carries them: counting them would turn one copper object into
        // 172 (S5M0PCBA1's GND pour has 171 holes).
        if (role == QLatin1String("region_hole"))
            continue;

        if (net.isEmpty()) {
            ++c.copperWithoutNet;
            continue;
        }
        ++c.copperObjects;
        NetNode& n = byName[net];
        n.name = net;
        if (role == QLatin1String("track"))
            ++n.tracks;
        else if (role == QLatin1String("arc"))
            ++n.arcs;
        else if (role == QLatin1String("via"))
            ++n.vias;
        else if (role == QLatin1String("fill"))
            ++n.fills;
        else if (role == QLatin1String("region"))
            ++n.regions;
        else
            c.warnings.append(QStringLiteral("unknown pcb.role '%1' — not counted as copper")
                                  .arg(role));
    }

    for (auto& kv : byName) {
        NetNode& n = kv.second;
        // Sorted, NOT de-duplicated: a board that carries the same designator
        // twice (S5M0PCBA1 has two C118) really has two pads there, and the pad
        // totals have to add up. The set-based comparison below collapses them
        // on its own.
        std::sort(n.pads.begin(), n.pads.end());
        c.nets.push_back(n);
    }
    std::sort(c.nets.begin(), c.nets.end(),
              [](const NetNode& a, const NetNode& b) { return a.name < b.name; });
    c.nets.shrink_to_fit();
    return c;
}

QString connectivityToText(const Connectivity& c, const QString& source)
{
    QStringList out;
    out << QStringLiteral("PCB connectivity — %1").arg(source);
    out << QStringLiteral("%1 net(s) · %2 pad(s) (%3 without net) · %4 copper object(s) "
                          "(%5 without net) · %6 tagged entit(ies)")
               .arg(c.nets.size())
               .arg(c.pads)
               .arg(c.padsWithoutNet)
               .arg(c.copperObjects)
               .arg(c.copperWithoutNet)
               .arg(c.entities);
    for (const NetNode& n : c.nets) {
        QStringList members;
        for (const PadRef& p : n.pads)
            members << padText(p);
        out << QStringLiteral("NET %1  pads=%2 copper=%3 (t%4 a%5 v%6 f%7 r%8)  %9")
                   .arg(n.name)
                   .arg(n.pads.size())
                   .arg(n.copper())
                   .arg(n.tracks)
                   .arg(n.arcs)
                   .arg(n.vias)
                   .arg(n.fills)
                   .arg(n.regions)
                   .arg(members.join(QLatin1Char(' ')));
    }
    for (const QString& w : c.warnings)
        out << QStringLiteral("warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

QJsonObject connectivityToJson(const Connectivity& c)
{
    QJsonObject root;
    root.insert(QStringLiteral("units"), QStringLiteral("mm"));
    QJsonObject stats;
    stats.insert(QStringLiteral("nets"), int(c.nets.size()));
    stats.insert(QStringLiteral("pads"), c.pads);
    stats.insert(QStringLiteral("pads_without_net"), c.padsWithoutNet);
    stats.insert(QStringLiteral("copper_objects"), c.copperObjects);
    stats.insert(QStringLiteral("copper_without_net"), c.copperWithoutNet);
    stats.insert(QStringLiteral("entities"), c.entities);
    root.insert(QStringLiteral("stats"), stats);
    QJsonArray nets;
    for (const NetNode& n : c.nets) {
        QJsonObject o;
        o.insert(QStringLiteral("name"), n.name);
        QJsonArray pads;
        for (const PadRef& p : n.pads) {
            QJsonObject po;
            po.insert(QStringLiteral("designator"), p.designator);
            po.insert(QStringLiteral("pad"), p.pad);
            pads.append(po);
        }
        o.insert(QStringLiteral("pads"), pads);
        QJsonObject copper;
        copper.insert(QStringLiteral("tracks"), n.tracks);
        copper.insert(QStringLiteral("arcs"), n.arcs);
        copper.insert(QStringLiteral("vias"), n.vias);
        copper.insert(QStringLiteral("fills"), n.fills);
        copper.insert(QStringLiteral("regions"), n.regions);
        o.insert(QStringLiteral("copper"), copper);
        nets.append(o);
    }
    root.insert(QStringLiteral("nets"), nets);
    return root;
}

CrossReport crossCheck(const sch::Netlist& sch, const Connectivity& pcb)
{
    CrossReport r;
    r.schNets = int(sch.nets.size());
    r.schNamedNets = sch.stats.namedNets;
    r.pcbNets = int(pcb.nets.size());

    // Schematic side: pad sets by net name (unnamed nets keep an empty name and
    // therefore never pair by name — they can still pair by content below).
    std::map<QString, std::set<QString>> schByName;
    for (const sch::NetEntry& n : sch.nets) {
        std::set<QString>& set = schByName[n.name];
        for (const sch::NetPin& p : n.pins)
            set.insert(padText(padRef(p.designator, p.pin)));
    }
    std::map<QString, std::set<QString>> pcbByName;
    for (const NetNode& n : pcb.nets)
        pcbByName[n.name] = padSet(n.pads);

    // 1. Pair by name.
    std::set<QString> pairedPcb, pairedSch;
    for (const auto& kv : pcbByName) {
        const QString& name = kv.first;
        const auto it = schByName.find(name);
        if (it == schByName.end())
            continue;
        r.bothByName += 1;
        pairedPcb.insert(name);
        pairedSch.insert(name);
        if (it->second == kv.second) {
            r.identical += 1;
        } else {
            r.differing += 1;
            NetMismatch m;
            m.net = name;
            for (const QString& p : kv.second)
                if (!it->second.count(p))
                    m.missingOnSch << p;
            for (const QString& p : it->second)
                if (!kv.second.count(p))
                    m.missingOnPcb << p;
            r.mismatches.push_back(std::move(m));
        }
    }

    // 2. Pair what is left by content: identical pad set under another name is
    //    a rename, not a divergence (Altium names board nets after their first
    //    pad). A pad set shared by several nets pairs once, deterministically.
    // Only a NAMED net can be renamed: an unnamed net carries no name to be
    // different from, so it is left to the "one side only" buckets below.
    std::multimap<std::set<QString>, QString> schByContent;
    for (const auto& kv : schByName)
        if (!kv.first.isEmpty() && !pairedSch.count(kv.first))
            schByContent.emplace(kv.second, kv.first);
    for (const auto& kv : pcbByName) {
        if (pairedPcb.count(kv.first))
            continue;
        const auto range = schByContent.equal_range(kv.second);
        if (range.first == range.second)
            continue;
        const QString schName = range.first->second;
        schByContent.erase(range.first);
        pairedPcb.insert(kv.first);
        pairedSch.insert(schName);
        RenamedNet rn;
        rn.pcbNet = kv.first;
        rn.schNet = schName;
        rn.pads = int(kv.second.size());
        r.renames.push_back(std::move(rn));
    }
    r.renamed = int(r.renames.size());

    // 3. What is left is explained by nothing.
    for (const auto& kv : pcbByName)
        if (!pairedPcb.count(kv.first))
            r.pcbOnlyList << kv.first;
    for (const auto& kv : schByName)
        if (!pairedSch.count(kv.first))
            r.schOnlyList << kv.first;
    r.pcbOnlyByName = int(r.pcbOnlyList.size());
    r.schOnlyByName = int(r.schOnlyList.size());
    r.pcbOnly = r.pcbOnlyList.size();
    r.schOnly = r.schOnlyList.size();

    // 4. Pads claimed by no net of the other side: the sharpest signal, because
    //    it does not depend on names or on how nets were paired.
    std::set<QString> allSch, allPcb;
    for (const auto& kv : schByName)
        allSch.insert(kv.second.begin(), kv.second.end());
    for (const auto& kv : pcbByName)
        allPcb.insert(kv.second.begin(), kv.second.end());
    for (const QString& p : allPcb)
        if (!allSch.count(p))
            r.padsOnlyOnPcbList << p;
    for (const QString& p : allSch)
        if (!allPcb.count(p))
            r.padsOnlyOnSchList << p;
    r.padsOnlyOnPcb = int(r.padsOnlyOnPcbList.size());
    r.padsOnlyOnSch = int(r.padsOnlyOnSchList.size());

    if (pcb.nets.empty())
        r.warnings << QStringLiteral("the board side has no nets — is the open document "
                                     "really a .PcbDoc?");
    if (sch.nets.empty())
        r.warnings << QStringLiteral("the schematic side has no nets");
    return r;
}

QString crossToText(const CrossReport& r, const QString& schLabel, const QString& pcbLabel)
{
    QStringList out;
    out << QStringLiteral("Cross-check schematic netlist vs board connectivity");
    out << QStringLiteral("  schematic: %1 — %2 net(s), %3 named")
               .arg(schLabel)
               .arg(r.schNets)
               .arg(r.schNamedNets);
    out << QStringLiteral("  board:     %1 — %2 net(s)").arg(pcbLabel).arg(r.pcbNets);
    out << QStringLiteral("  paired by name: %1 (%2 identical pads, %3 differ)")
               .arg(r.bothByName)
               .arg(r.identical)
               .arg(r.differing);
    out << QStringLiteral("  renamed (same pads, other name): %1").arg(r.renamed);
    out << QStringLiteral("  board-only net(s): %1 · schematic-only net(s): %2")
               .arg(r.pcbOnly)
               .arg(r.schOnly);
    out << QStringLiteral("  pads claimed by no net on the other side: %1 on the board, "
                          "%2 in the schematic")
               .arg(r.padsOnlyOnPcb)
               .arg(r.padsOnlyOnSch);

    if (!r.mismatches.empty()) {
        out << QStringLiteral("DIVERGENCES (same name, different pads):");
        for (const NetMismatch& m : r.mismatches) {
            out << QStringLiteral("  %1: %2 pad(s) only on the board, %3 only in the schematic")
                       .arg(m.net)
                       .arg(m.missingOnSch.size())
                       .arg(m.missingOnPcb.size());
            if (!m.missingOnSch.isEmpty())
                out << QStringLiteral("      board only:      %1")
                           .arg(m.missingOnSch.join(QLatin1Char(' ')));
            if (!m.missingOnPcb.isEmpty())
                out << QStringLiteral("      schematic only:  %1")
                           .arg(m.missingOnPcb.join(QLatin1Char(' ')));
        }
    }
    if (!r.renames.empty()) {
        out << QStringLiteral("RENAMED (identical pads, different name):");
        for (const RenamedNet& n : r.renames)
            out << QStringLiteral("  %1 ⇐ %2 (%3 pad(s))").arg(n.pcbNet, n.schNet).arg(n.pads);
    }
    if (!r.pcbOnlyList.isEmpty())
        out << QStringLiteral("BOARD-ONLY NETS: %1").arg(r.pcbOnlyList.join(QLatin1Char(' ')));
    if (!r.schOnlyList.isEmpty())
        out << QStringLiteral("SCHEMATIC-ONLY NETS: %1")
                   .arg(r.schOnlyList.join(QLatin1Char(' ')));
    if (!r.padsOnlyOnPcbList.isEmpty())
        out << QStringLiteral("PADS ONLY ON THE BOARD: %1")
                   .arg(r.padsOnlyOnPcbList.join(QLatin1Char(' ')));
    if (!r.padsOnlyOnSchList.isEmpty())
        out << QStringLiteral("PADS ONLY IN THE SCHEMATIC: %1")
                   .arg(r.padsOnlyOnSchList.join(QLatin1Char(' ')));
    for (const QString& w : r.warnings)
        out << QStringLiteral("warning: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
