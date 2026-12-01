#include "pcb/Eco.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <QJsonArray>
#include <QSet>

#include "doc/Annotations.h"
#include "doc/EntitiesEx.h"
#include "pcb/Connectivity.h"
#include "pcb/Constraints.h"
#include "pcb/CrossSelect.h"
#include "pcb/DesignRules.h"
#include "pcb/FootprintLib.h"
#include "pcb/RuleEdit.h"
#include "pcb/RuleSets.h"

namespace viki {
namespace pcb {

const char* ecoStateId(EcoState s)
{
    switch (s) {
    case EcoState::Pending:
        return "pending";
    case EcoState::Applied:
        return "applied";
    case EcoState::Refused:
        return "refused";
    case EcoState::Skipped:
        return "skipped";
    }
    return "pending";
}

const char* ecoKindId(EcoKind k)
{
    switch (k) {
    case EcoKind::NetAdded:
        return "net.add";
    case EcoKind::NetRemoved:
        return "net.rm";
    case EcoKind::NetRenamed:
        return "net.ren";
    case EcoKind::NetChanged:
        return "net.chg";
    case EcoKind::ComponentAdded:
        return "comp.add";
    case EcoKind::ComponentRemoved:
        return "comp.rm";
    case EcoKind::DesignatorChanged:
        return "comp.desig";
    case EcoKind::FootprintChanged:
        return "fp.chg";
    case EcoKind::ValueChanged:
        return "val.chg";
    case EcoKind::ConstraintAdded:
        return "con.add";
    case EcoKind::ConstraintChanged:
        return "con.chg";
    }
    return "net.add";
}

QString ecoKindLabel(EcoKind k)
{
    switch (k) {
    case EcoKind::NetAdded:
        return QStringLiteral("net added");
    case EcoKind::NetRemoved:
        return QStringLiteral("net removed");
    case EcoKind::NetRenamed:
        return QStringLiteral("net renamed");
    case EcoKind::NetChanged:
        return QStringLiteral("net changed");
    case EcoKind::ComponentAdded:
        return QStringLiteral("component added");
    case EcoKind::ComponentRemoved:
        return QStringLiteral("component removed");
    case EcoKind::DesignatorChanged:
        return QStringLiteral("designator changed");
    case EcoKind::FootprintChanged:
        return QStringLiteral("footprint changed");
    case EcoKind::ValueChanged:
        return QStringLiteral("value changed");
    case EcoKind::ConstraintAdded:
        return QStringLiteral("constraint added");
    case EcoKind::ConstraintChanged:
        return QStringLiteral("constraint changed");
    }
    return QString();
}

int EcoDiff::countOf(EcoKind kind) const
{
    return int(std::count_if(entries.begin(), entries.end(),
                             [kind](const EcoEntry& e) { return e.kind == kind; }));
}

int EcoDiff::countOf(EcoState state) const
{
    return int(std::count_if(entries.begin(), entries.end(),
                             [state](const EcoEntry& e) { return e.state == state; }));
}

int EcoDiff::applicableCount() const
{
    return int(std::count_if(entries.begin(), entries.end(),
                             [](const EcoEntry& e) { return e.applicable; }));
}

EcoEntry* EcoDiff::byId(const QString& id)
{
    for (EcoEntry& e : entries)
        if (e.id == id)
            return &e;
    return nullptr;
}

const EcoEntry* EcoDiff::byId(const QString& id) const
{
    for (const EcoEntry& e : entries)
        if (e.id == id)
            return &e;
    return nullptr;
}

namespace {

// ------------------------------------------------------------------ spelling
QString upper(const QString& s) { return s.trimmed().toUpper(); }

// Pad numbers compare with leading zeros stripped: the board writes "01" where
// the symbol writes "1" (the contract of pcb/Connectivity.h). A pad named "A1"
// or "GND" keeps its spelling.
QString normPad(const QString& p)
{
    const QString s = p.trimmed();
    int i = 0;
    while (i + 1 < s.size() && s.at(i) == QLatin1Char('0') && s.at(i + 1).isDigit())
        ++i;
    return s.mid(i);
}

QString padKey(const QString& ref, const QString& pad)
{
    return upper(ref) + QLatin1Char('|') + normPad(pad);
}

QString padText(const QString& ref, const QString& pad)
{
    return ref.trimmed() + QLatin1Char('.') + pad.trimmed();
}

// "C7.1" -> {"C7", "1"} : the pad text is only ever built by padText().
bool splitPadText(const QString& text, QString* ref, QString* pad)
{
    const int dot = text.lastIndexOf(QLatin1Char('.'));
    if (dot <= 0 || dot + 1 >= text.size())
        return false;
    *ref = text.left(dot);
    *pad = text.mid(dot + 1);
    return true;
}

// The spelling a designator is PAIRED on when the two sides disagree about case
// or about hyphen vs underscore — exactly the S5M0 pair (the sheet's "VREG-5V",
// the board's "VREG_5V"). Used only to PAIR, never to hide a difference: the
// entry still names both spellings.
QString pairingKey(const QString& ref)
{
    return upper(ref).replace(QLatin1Char('-'), QLatin1Char('_'));
}

QStringList firstN(const QStringList& list, int n)
{
    if (list.size() <= n)
        return list;
    QStringList out = list.mid(0, n);
    out.append(QStringLiteral("… %1 more").arg(list.size() - n));
    return out;
}

// The names inside `InNet('a','b')`-style expressions of ONE function.
QStringList scopeArgs(const QString& expr, const QString& function)
{
    QStringList out;
    const QString needle = function + QLatin1Char('(');
    int at = expr.indexOf(needle, 0, Qt::CaseInsensitive);
    while (at >= 0) {
        const int close = expr.indexOf(QLatin1Char(')'), at);
        if (close < 0)
            break;
        const QString inside = expr.mid(at + needle.size(), close - at - needle.size());
        for (const QString& part : inside.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            QString v = part.trimmed();
            if (v.size() >= 2
                && ((v.startsWith(QLatin1Char('\'')) && v.endsWith(QLatin1Char('\'')))
                    || (v.startsWith(QLatin1Char('"')) && v.endsWith(QLatin1Char('"')))))
                v = v.mid(1, v.size() - 2);
            if (!v.isEmpty())
                out << v;
        }
        at = expr.indexOf(needle, close, Qt::CaseInsensitive);
    }
    return out;
}

// ------------------------------------------------------------------ the sides
struct CompInfo {
    QString ref;      // the spelling THIS side uses
    QString footprint;
    QString value;
    QStringList pads; // pad / pin names, in first-seen order (sorted by caller)
};

struct SideInfo {
    // net name -> the pads it claims, "REF.PAD", sorted
    std::map<QString, QStringList> netPads;
    // net name -> copper objects carrying it (board only, 0 on a sheet)
    std::map<QString, int> netCopper;
    // upper(ref) -> the part
    std::map<QString, CompInfo> comps;
    int nets = 0;
};

void addCompPad(SideInfo& side, const QString& ref, const QString& pad)
{
    const QString key = upper(ref);
    if (key.isEmpty() || pad.trimmed().isEmpty())
        return;
    CompInfo& c = side.comps[key];
    if (c.ref.isEmpty())
        c.ref = ref.trimmed();
    const QString p = normPad(pad);
    for (const QString& have : c.pads)
        if (have.compare(p, Qt::CaseInsensitive) == 0)
            return;
    c.pads << p;
}

// The spelling a side uses for a designator: the COMPONENT RECORD wins over a
// pin's tag. Measured on S5M0PCBA1 — the sheet's block is labelled "PICKIT"
// while its own pins carry "PicKit", so pad texts built from the pins alone read
// as a different pad from the board's. One spelling per part per side, or the
// diff reports differences that only exist in the reader.
QString canonicalRef(const SideInfo& side, const QString& ref)
{
    const auto it = side.comps.find(upper(ref));
    if (it != side.comps.end() && !it->second.ref.isEmpty())
        return it->second.ref;
    return ref.trimmed();
}

// Pad SETS compare by KEY — designator upper-cased, pad number with its leading
// zeros stripped (the contract of pcb/Connectivity.h) — while what a report
// prints stays the side's own spelling.
QStringList padKeys(const QStringList& texts)
{
    QStringList keys;
    keys.reserve(texts.size());
    for (const QString& t : texts) {
        QString ref, pad;
        if (splitPadText(t, &ref, &pad))
            keys << padKey(ref, pad);
        else
            keys << upper(t);
    }
    keys.sort();
    return keys;
}

// Two pad-name lists are the same set, case-insensitively (a pad is "A1" or
// "1"; the case of a letter carries no meaning here).
bool padNamesEqual(const QStringList& a, const QStringList& b)
{
    if (a.size() != b.size())
        return false;
    QStringList x = a, y = b;
    for (QString& s : x)
        s = s.toUpper();
    for (QString& s : y)
        s = s.toUpper();
    x.sort();
    y.sort();
    return x == y;
}

SideInfo sheetSide(const sch::Netlist& nl)
{
    SideInfo s;
    s.nets = int(nl.nets.size());
    for (const sch::ComponentRec& c : nl.components) {
        const QString key = upper(c.designator);
        if (key.isEmpty())
            continue;
        CompInfo& ci = s.comps[key];
        if (ci.ref.isEmpty()) {
            ci.ref = c.designator;
            ci.footprint = c.footprint;
            ci.value = c.value;
        }
    }
    for (const sch::NetEntry& n : nl.nets)
        for (const sch::NetPin& p : n.pins)
            addCompPad(s, p.designator, p.pin);
    for (const sch::OrphanPin& o : nl.orphans)
        addCompPad(s, o.designator, o.pin);
    for (auto& kv : s.comps)
        kv.second.pads.sort();
    // The nets only AFTER every component spelling is known, so a net's pad
    // texts are written with the side's canonical designator.
    for (const sch::NetEntry& n : nl.nets) {
        QStringList pads;
        for (const sch::NetPin& p : n.pins)
            pads << padText(canonicalRef(s, p.designator), p.pin);
        pads.sort();
        s.netPads[n.name] = pads;
    }
    return s;
}

SideInfo boardSide(const Document& board, const Connectivity& conn)
{
    SideInfo s;
    s.nets = int(conn.nets.size());
    // Every designator the board DRAWS (E5's rule: pads, silkscreen, the
    // designator text) — a part whose pads carry no tag still exists.
    for (const QString& ref : drawingRefs(board)) {
        const QString key = upper(ref);
        if (key.isEmpty())
            continue;
        CompInfo& c = s.comps[key];
        if (c.ref.isEmpty())
            c.ref = ref;
    }
    for (const EntityId id : board.drawOrder()) {
        const Entity* e = board.entity(id);
        if (!e)
            continue;
        const QJsonObject& tags = e->extra();
        const QString comp = tags.value(QStringLiteral("pcb.comp")).toString();
        if (comp.isEmpty())
            continue;
        addCompPad(s, comp,
                   tags.value(QStringLiteral("pcb.pad")).toString());
    }
    for (auto& kv : s.comps)
        kv.second.pads.sort();

    // The component table (Components6): the only place a board states a
    // FOOTPRINT, and the place a native board can state a VALUE.
    const QJsonArray rows = board.pcbComponents().value(QStringLiteral("components")).toArray();
    for (const QJsonValue& v : rows) {
        const QJsonObject row = v.toObject();
        const QString key = upper(row.value(QStringLiteral("designator")).toString());
        if (key.isEmpty() || !s.comps.count(key))
            continue;
        CompInfo& c = s.comps[key];
        c.footprint = row.value(QStringLiteral("pattern")).toString();
        c.value = row.value(QStringLiteral("value")).toString();
    }
    for (const NetNode& n : conn.nets) {
        QStringList pads;
        for (const PadRef& p : n.pads)
            pads << padText(canonicalRef(s, p.designator), p.pad);
        pads.sort();
        s.netPads[n.name] = pads;
        s.netCopper[n.name] = n.copper();
    }
    return s;
}

// The entities of one component, in draw order.
std::vector<EntityId> entitiesOf(const Document& board, const QString& ref)
{
    std::vector<EntityId> out;
    for (const EntityId id : board.drawOrder()) {
        const Entity* e = board.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.comp")).toString() == ref)
            out.push_back(id);
    }
    return out;
}

// The board pads of one "REF.PAD" text, by the tags (never by an EntityId the
// diff may have outlived).
EntityId boardPadEntity(const Document& board, const QString& ref, const QString& pad)
{
    for (const EntityId id : board.drawOrder()) {
        const Entity* e = board.entity(id);
        if (!e)
            continue;
        const QJsonObject& tags = e->extra();
        if (tags.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (upper(tags.value(QStringLiteral("pcb.comp")).toString()) != upper(ref))
            continue;
        if (normPad(tags.value(QStringLiteral("pcb.pad")).toString()) != normPad(pad))
            continue;
        return id;
    }
    return kInvalidEntityId;
}

QString ruleScopeExpression(const QString& targetKind, const QString& target)
{
    if (targetKind == QLatin1String("class"))
        return QStringLiteral("InNetClass('%1')").arg(target);
    if (targetKind == QLatin1String("component"))
        return QStringLiteral("InComponent('%1')").arg(target);
    return QStringLiteral("InNet('%1')").arg(target);
}

const char* const kEcoSetName = "eco";

} // namespace

// ============================================================== the diff itself

EcoGeometry loadEcoGeometry(const QString& path)
{
    EcoGeometry g;
    g.path = path;
    if (path.isEmpty()) {
        g.error = QStringLiteral("no library path was given");
        return g;
    }
    g.library = readPcbLib(path);
    g.loaded = g.library.ok;
    if (!g.loaded)
        g.error = g.library.error.isEmpty() ? QStringLiteral("the reader refused the file")
                                            : g.library.error;
    return g;
}

EcoDiff buildEcoDiff(const Document& sheet, const QString& sheetLabel,
                     const Document& board, const QString& boardLabel,
                     const EcoGeometry* geometry, const EcoPlacement& placement)
{
    EcoDiff d;
    d.sheetLabel = sheetLabel;
    d.boardLabel = boardLabel;

    const sch::Netlist nl = sch::buildNetlist(sheet);
    const Connectivity conn = buildConnectivity(board);
    const SideInfo sch = sheetSide(nl);
    const SideInfo brd = boardSide(board, conn);
    d.sheetComponents = int(sch.comps.size());
    d.boardComponents = int(brd.comps.size());
    d.sheetNets = sch.nets;
    d.boardNets = brd.nets;

    QSet<QString> seenIds;

    auto push = [&d, &seenIds](EcoEntry entry) {
        if (entry.id.isEmpty())
            entry.id = QLatin1String(ecoKindId(entry.kind)) + QLatin1Char(':') + entry.subject;
        QString unique = entry.id;
        int n = 2;
        while (seenIds.contains(unique)) {
            unique = entry.id + QStringLiteral("#%1").arg(n);
            ++n;
        }
        entry.id = unique;
        seenIds.insert(unique);
        d.entries.push_back(entry);
    };

    // ------------------------------------------------------------------- nets
    // Same name on both sides: the pad sets are the evidence.
    std::map<QString, QStringList> sheetOnly;
    std::map<QString, QStringList> boardOnly;
    for (const auto& kv : sch.netPads) {
        const QString& name = kv.first;
        const QStringList& a = kv.second;
        const auto it = brd.netPads.find(name);
        if (it == brd.netPads.end()) {
            sheetOnly[name] = a;
            continue;
        }
        if (padKeys(it->second) == padKeys(a))
            continue;
        EcoEntry e;
        e.kind = EcoKind::NetChanged;
        e.subject = name;
        e.net = name;
        e.sheetNet = name;
        QStringList missing, excess;
        {
            const QStringList boardKeys = padKeys(it->second);
            const QStringList sheetKeys = padKeys(a);
            for (const QString& p : a) {
                QString ref, pad;
                if (!splitPadText(p, &ref, &pad))
                    continue;
                if (!boardKeys.contains(padKey(ref, pad)))
                    missing << p;
            }
            for (const QString& p : it->second) {
                QString ref, pad;
                if (!splitPadText(p, &ref, &pad))
                    continue;
                if (!sheetKeys.contains(padKey(ref, pad)))
                    excess << p;
            }
        }
        e.pads = missing;
        e.excessPads = excess;
        e.evidence << QStringLiteral("pad(s) in the schematic, not on the board: %1")
                          .arg(missing.isEmpty() ? QStringLiteral("none")
                                                 : firstN(missing, 8).join(QLatin1Char(' ')))
                   << QStringLiteral("pad(s) on the board, not in the schematic: %1")
                          .arg(excess.isEmpty() ? QStringLiteral("none")
                                                : firstN(excess, 8).join(QLatin1Char(' ')));
        QStringList blocked;
        for (const QString& p : missing) {
            QString ref, pad;
            if (!splitPadText(p, &ref, &pad))
                continue;
            const EntityId id = boardPadEntity(board, ref, pad);
            if (id == kInvalidEntityId) {
                blocked << QStringLiteral("%1 (the part is not on the board)").arg(p);
                continue;
            }
            const QString other =
                board.entity(id)->extra().value(QStringLiteral("pcb.net")).toString();
            if (!other.isEmpty() && other != name)
                blocked << QStringLiteral("%1 (carries net %2)").arg(p, other);
        }
        e.applicable = blocked.isEmpty();
        if (!e.applicable) {
            e.reason = QStringLiteral("cannot assign the net: %1")
                           .arg(firstN(blocked, 6).join(QStringLiteral(", ")));
        } else {
            e.action = missing.isEmpty()
                           ? QStringLiteral("nothing to assign: the board already claims every "
                                            "pad of this net")
                           : QStringLiteral("assign net '%1' to %2 pad(s): %3")
                                 .arg(name)
                                 .arg(missing.size())
                                 .arg(firstN(missing, 8).join(QLatin1Char(' ')));
            if (!excess.isEmpty())
                e.action += QStringLiteral(" — the %1 pad(s) %2 stay on the net (not cleared: "
                                           "that is another entry's business)")
                                .arg(excess.size())
                                .arg(firstN(excess, 4).join(QLatin1Char(' ')));
        }
        push(e);
    }
    for (const auto& kv : brd.netPads)
        if (!sch.netPads.count(kv.first))
            boardOnly[kv.first] = kv.second;

    // Names differ, pads identical: a RENAME, and the pad set is what says so.
    std::vector<std::pair<QString, QString>> renamePairs; // {sheet net, board net}
    {
        std::vector<std::pair<QString, QString>> candidates;
        for (const auto& s : sheetOnly)
            for (const auto& b : boardOnly)
                if (!s.second.isEmpty() && padKeys(s.second) == padKeys(b.second))
                    candidates.push_back({s.first, b.first});
        std::sort(candidates.begin(), candidates.end());
        QSet<QString> usedSheet, usedBoard;
        for (const auto& c : candidates) {
            if (usedSheet.contains(c.first) || usedBoard.contains(c.second))
                continue;
            usedSheet.insert(c.first);
            usedBoard.insert(c.second);
            renamePairs.push_back(c);
            sheetOnly.erase(c.first);
            boardOnly.erase(c.second);
        }
    }

    // A rename would silently re-target a design rule scoped on the old name.
    RuleLibrary lib;
    NetClassSet classes;
    ClearanceMatrix matrix;
    const bool hasDesign = !board.pcbDesign().isEmpty();
    if (hasDesign)
        pcbDesignFromJson(board.pcbDesign(), classes, lib, matrix);

    for (const auto& pair : renamePairs) {
        const QString& from = pair.second; // the board's spelling
        const QString& to = pair.first;    // the sheet's
        EcoEntry e;
        e.kind = EcoKind::NetRenamed;
        e.subject = to;
        e.net = from;
        e.sheetNet = to;
        e.pads = sch.netPads.at(to);
        QStringList rules;
        if (hasDesign) {
            for (const RuleSet& set : lib.sets)
                for (const DesignRule& r : set.rules.rules)
                    for (const QString& expr : {r.scope1, r.scope2})
                        if (scopeArgs(expr, QStringLiteral("InNet")).contains(from, Qt::CaseInsensitive))
                            rules << QStringLiteral("'%1' in set '%2'").arg(r.name, set.name);
        }
        int copper = 0;
        const auto ci = brd.netCopper.find(from);
        if (ci != brd.netCopper.end())
            copper = ci->second;
        e.evidence << QStringLiteral("%1 pad(s), %2 copper object(s) — the pad set is identical on "
                                     "both sides")
                          .arg(e.pads.size())
                          .arg(copper);
        e.applicable = rules.isEmpty();
        if (!e.applicable) {
            e.reason = QStringLiteral("design rule(s) %1 are scoped InNet('%2'): renaming would "
                                      "silently re-target them to nothing")
                           .arg(firstN(rules, 4).join(QStringLiteral(", ")), from);
        } else {
            e.action = QStringLiteral("rewrite pcb.net on %1 pad(s) and %2 copper object(s): '%3' → '%4'")
                           .arg(e.pads.size())
                           .arg(copper)
                           .arg(from, to);
        }
        push(e);
    }

    for (const auto& kv : sheetOnly) {
        const QString& name = kv.first;
        const QStringList& pads = kv.second;
        EcoEntry e;
        e.kind = EcoKind::NetAdded;
        e.subject = name;
        e.sheetNet = name;
        e.pads = pads;
        e.evidence << QStringLiteral("the board has no net named '%1'").arg(name)
                   << QStringLiteral("%1 pad(s) in the schematic: %2")
                          .arg(pads.size())
                          .arg(firstN(pads, 10).join(QLatin1Char(' ')));
        QStringList blocked;
        for (const QString& p : pads) {
            QString ref, pad;
            if (!splitPadText(p, &ref, &pad))
                continue;
            const EntityId id = boardPadEntity(board, ref, pad);
            if (id == kInvalidEntityId) {
                blocked << QStringLiteral("%1 (the part is not on the board)").arg(p);
                continue;
            }
            const QString other =
                board.entity(id)->extra().value(QStringLiteral("pcb.net")).toString();
            if (!other.isEmpty())
                blocked << QStringLiteral("%1 (already on net %2)").arg(p, other);
        }
        e.applicable = blocked.isEmpty() && !pads.isEmpty();
        if (pads.isEmpty()) {
            e.reason = QStringLiteral("the net names no pad on the schematic: there is nothing to "
                                      "assign on the board");
        } else if (!blocked.isEmpty()) {
            e.reason = QStringLiteral("cannot assign the net, %1 pad(s) refuse it: %2")
                           .arg(blocked.size())
                           .arg(firstN(blocked, 6).join(QStringLiteral(", ")));
        } else {
            e.action = QStringLiteral("assign net '%1' to %2 pad(s): %3")
                           .arg(name)
                           .arg(pads.size())
                           .arg(firstN(pads, 8).join(QLatin1Char(' ')));
        }
        push(e);
    }

    for (const auto& kv : boardOnly) {
        const QString& name = kv.first;
        const QStringList& pads = kv.second;
        EcoEntry e;
        e.kind = EcoKind::NetRemoved;
        e.subject = name;
        e.net = name;
        e.pads = pads;
        int copper = 0;
        const auto ci = brd.netCopper.find(name);
        if (ci != brd.netCopper.end())
            copper = ci->second;
        e.evidence << QStringLiteral("the schematic has no net named '%1'").arg(name)
                   << QStringLiteral("%1 pad(s), %2 copper object(s) on the board")
                          .arg(pads.size())
                          .arg(copper);
        e.applicable = copper == 0;
        if (!e.applicable) {
            e.reason = QStringLiteral("the net is ROUTED (%1 copper object(s)): clearing it would "
                                      "leave copper ending on nothing — remove the tracks first "
                                      "(PCBTRACKDEL) and re-run ECODIFF")
                           .arg(copper);
        } else {
            e.action = pads.isEmpty()
                           ? QStringLiteral("nothing to clear: the net claims no pad")
                           : QStringLiteral("clear net '%1' from %2 pad(s): %3")
                                 .arg(name)
                                 .arg(pads.size())
                                 .arg(firstN(pads, 8).join(QLatin1Char(' ')));
        }
        push(e);
    }

    // ------------------------------------------------------------- components
    QSet<QString> usedSheetComp, usedBoardComp;
    std::vector<QPair<QString, QString>> compPairs; // {sheet key, board key}
    for (const auto& kv : sch.comps) {
        const auto it = brd.comps.find(kv.first);
        if (it == brd.comps.end())
            continue;
        compPairs.push_back({kv.first, it->first});
        usedSheetComp.insert(kv.first);
        usedBoardComp.insert(it->first);
    }
    // Leftovers: pair the ones whose pad set is identical and which are the only
    // candidate on both sides — that is a designator change, and it is evidenced.
    {
        QStringList sheetLeft, boardLeft;
        for (const auto& kv : sch.comps)
            if (!usedSheetComp.contains(kv.first))
                sheetLeft << kv.first;
        for (const auto& kv : brd.comps)
            if (!usedBoardComp.contains(kv.first))
                boardLeft << kv.first;
        for (const QString& sk : sheetLeft) {
            if (usedSheetComp.contains(sk))
                continue;
            const CompInfo& s = sch.comps.at(sk);
            QStringList candidates;
            for (const QString& bk : boardLeft) {
                if (usedBoardComp.contains(bk))
                    continue;
                const CompInfo& b = brd.comps.at(bk);
                if (!s.pads.isEmpty() && padNamesEqual(s.pads, b.pads))
                    candidates << bk;
            }
            // Only an UNIQUE pair on both sides: a pad set alone is not proof
            // that two parts are the same part.
            if (candidates.size() != 1)
                continue;
            const QString bk = candidates.front();
            int back = 0;
            for (const QString& other : sheetLeft) {
                if (usedSheetComp.contains(other))
                    continue;
                const CompInfo& o = sch.comps.at(other);
                if (!o.pads.isEmpty() && padNamesEqual(o.pads, brd.comps.at(bk).pads))
                    ++back;
            }
            if (back != 1)
                continue;
            compPairs.push_back({sk, bk});
            usedSheetComp.insert(sk);
            usedBoardComp.insert(bk);
        }
    }

    for (const auto& pair : compPairs) {
        const CompInfo& s = sch.comps.at(pair.first);
        const CompInfo& b = brd.comps.at(pair.second);
        const bool spelling = s.ref != b.ref;
        if (spelling) {
            EcoEntry e;
            e.kind = EcoKind::DesignatorChanged;
            e.subject = s.ref;
            e.designator = s.ref;
            e.oldDesignator = b.ref;
            e.evidence << QStringLiteral("the sheet writes '%1', the board '%2'").arg(s.ref, b.ref)
                       << QStringLiteral("%1 pad(s), identical on both sides: %2")
                              .arg(s.pads.size())
                              .arg(firstN(s.pads, 10).join(QLatin1Char(' ')));
            if (!s.footprint.isEmpty() && !b.footprint.isEmpty()
                && s.footprint.compare(b.footprint, Qt::CaseInsensitive) != 0)
                e.evidence << QStringLiteral("footprints still differ ('%1' vs '%2') — that is "
                                             "another entry")
                                  .arg(s.footprint, b.footprint);
            e.applicable = !b.ref.isEmpty();
            if (!e.applicable)
                e.reason = QStringLiteral("the board's spelling is empty: nothing to rename");
            else
                e.action = QStringLiteral("rename '%1' → '%2' on every entity of the part (pcb.comp "
                                          "tags, the designator text, the component table row)")
                               .arg(b.ref, s.ref);
            push(e);
        }
        if (!s.footprint.isEmpty() && !b.footprint.isEmpty()
            && s.footprint.compare(b.footprint, Qt::CaseInsensitive) != 0) {
            EcoEntry e;
            e.kind = EcoKind::FootprintChanged;
            e.subject = s.ref;
            e.designator = s.ref;
            e.evidence << QStringLiteral("the sheet states footprint '%1', the board pattern '%2'")
                              .arg(s.footprint, b.footprint);
            e.applicable = false;
            e.reason = QStringLiteral("the pads of a pattern come from a footprint library "
                                      "(.PcbLib), which no document here carries: renaming the "
                                      "table's PATTERN would make the board claim a geometry it "
                                      "does not have");
            push(e);
        }
        if (!s.value.isEmpty() && !b.value.isEmpty() && s.value != b.value) {
            EcoEntry e;
            e.kind = EcoKind::ValueChanged;
            e.subject = s.ref;
            e.designator = s.ref;
            e.evidence << QStringLiteral("the sheet states value '%1', the board '%2'")
                              .arg(s.value, b.value);
            e.applicable = true;
            e.valueRaw = s.value; // the value the apply writes into the table
            e.action = QStringLiteral("set the component table's value for '%1': '%2' → '%3'")
                           .arg(s.ref, b.value, s.value);
            push(e);
        }
    }

    // Parts on one side only. A value / footprint comparison needs BOTH sides to
    // state one; a board imported from a .PcbDoc states no VALUE at all, and the
    // report says so once instead of inventing an entry per part.
    int boardCompsWithoutValue = 0;
    for (const auto& kv : brd.comps)
        if (kv.second.value.isEmpty())
            ++boardCompsWithoutValue;
    if (boardCompsWithoutValue > 0)
        d.warnings << QStringLiteral("the board states no value for %1 of its %2 component(s) "
                                     "(Components6 records PATTERN, not VALUE): value changes are "
                                     "not diffed")
                          .arg(boardCompsWithoutValue)
                          .arg(int(brd.comps.size()));

    for (const auto& kv : sch.comps) {
        if (usedSheetComp.contains(kv.first))
            continue;
        const CompInfo& s = kv.second;
        EcoEntry e;
        e.kind = EcoKind::ComponentAdded;
        e.subject = s.ref;
        e.designator = s.ref;
        e.pads = s.pads;
        e.footprint = s.footprint;
        e.position = placement.position;
        e.rotationDeg = placement.rotationDeg;
        e.evidence << QStringLiteral("the board draws no part '%1'").arg(s.ref)
                   << QStringLiteral("%1 pin(s) on the sheet: %2")
                          .arg(s.pads.size())
                          .arg(firstN(s.pads, 10).join(QLatin1Char(' ')));
        if (!s.value.isEmpty())
            e.evidence << QStringLiteral("value '%1', footprint '%2'")
                              .arg(s.value, s.footprint.isEmpty() ? QStringLiteral("(none stated)")
                                                                  : s.footprint);
        // Applicability is decided here, in order, and the FIRST missing piece is
        // the reason — never a discovery halfway through the apply.
        const PcbLibFootprint* fp = nullptr;
        if (s.footprint.isEmpty()) {
            e.reason = QStringLiteral("the sheet states no footprint for '%1' and the board holds "
                                      "no geometry for it: a part is placed from a footprint "
                                      "(.PcbLib), which no document here carries").arg(s.ref);
        } else if (!geometry) {
            e.reason = QStringLiteral("the board holds no geometry for '%1': its pads come from the "
                                      "footprint '%2' (.PcbLib) — name the library that carries it "
                                      "(`ECODIFF <sch> LIB <file.PcbLib|.IntLib>`)")
                           .arg(s.ref, s.footprint);
        } else if (!geometry->loaded) {
            e.reason = QStringLiteral("the footprint library '%1' could not be read (%2): the pads "
                                      "of '%3' are still unknown").arg(geometry->path,
                                                                       geometry->error, s.ref);
        } else if (!(fp = geometry->find(s.footprint))) {
            QStringList names = firstN(geometry->names(), 12);
            e.reason = QStringLiteral("the library '%1' carries no footprint '%2' (it carries: %3)")
                           .arg(geometry->path, s.footprint,
                                names.isEmpty() ? QStringLiteral("nothing") : names.join(QLatin1Char(' ')));
        } else {
            // The pattern is read: its pad NAMES are compared to the sheet's pins
            // before anything is poured. A pattern whose pads are not the sheet's
            // pins would place a part that cannot be connected — that is a
            // divergence to name, not a placement to make.
            QStringList libPads;
            for (const PcbLibPad& p : fp->pads)
                libPads << normPad(p.designator);
            QStringList sheetKeys, libKeys;
            for (const QString& p : s.pads)
                sheetKeys << p.toUpper();
            for (const QString& p : libPads)
                libKeys << p.toUpper();
            sheetKeys.sort();
            libKeys.sort();
            e.evidence << QStringLiteral("the library '%1' states '%2': %3 pad(s) %4, %5 drawn "
                                         "primitive(s), layer %6")
                              .arg(geometry->path, fp->name)
                              .arg(fp->padCount())
                              .arg(firstN(libPads, 10).join(QLatin1Char(' ')))
                              .arg(int(fp->tracks.size() + fp->arcs.size() + fp->fills.size()
                                       + fp->regions.size()))
                              .arg(fp->referenceLayer());
            if (sheetKeys != libKeys) {
                e.reason = QStringLiteral("the pattern '%1' states pad(s) %2 but the sheet's pins "
                                          "are %3: pouring it would place a part that cannot be "
                                          "connected")
                               .arg(s.footprint, firstN(libPads, 10).join(QLatin1Char(' ')),
                                    firstN(s.pads, 10).join(QLatin1Char(' ')));
            } else if (!placement.stated) {
                e.reason = QStringLiteral("the geometry of '%1' is found in '%2' (%3 pad(s)), but a "
                                          "new part has no position on a board: state one "
                                          "(`ECODIFF <sch> LIB <file> AT x,y [ROT deg]`)")
                               .arg(s.footprint, geometry->path)
                               .arg(fp->padCount());
            } else {
                e.applicable = true;
                e.action = QStringLiteral("pour '%1' from '%2' at %3: %4 pad(s) + contour, tagged "
                                          "like a placed part, in ONE transaction")
                               .arg(s.footprint, geometry->path, placement.text())
                               .arg(fp->padCount());
            }
        }
        push(e);
    }

    for (const auto& kv : brd.comps) {
        if (usedBoardComp.contains(kv.first))
            continue;
        const CompInfo& b = kv.second;
        EcoEntry e;
        e.kind = EcoKind::ComponentRemoved;
        e.subject = b.ref;
        e.designator = b.ref;
        e.pads = b.pads;
        const std::vector<EntityId> ids = entitiesOf(board, b.ref);
        int copper = 0;
        QStringList routed;
        for (const QString& pad : b.pads) {
            const EntityId id = boardPadEntity(board, b.ref, pad);
            if (id == kInvalidEntityId)
                continue;
            const QString net =
                board.entity(id)->extra().value(QStringLiteral("pcb.net")).toString();
            if (net.isEmpty())
                continue;
            const auto ci = brd.netCopper.find(net);
            if (ci == brd.netCopper.end() || ci->second == 0)
                continue;
            copper += ci->second;
            routed << QStringLiteral("%1 (%2)").arg(net).arg(ci->second);
        }
        e.evidence << QStringLiteral("the schematic names no part '%1'").arg(b.ref)
                   << QStringLiteral("%1 entity(ies) on the board, %2 pad(s): %3")
                          .arg(ids.size())
                          .arg(b.pads.size())
                          .arg(firstN(b.pads, 10).join(QLatin1Char(' ')));
        if (!b.footprint.isEmpty())
            e.evidence << QStringLiteral("pattern '%1'").arg(b.footprint);
        e.applicable = copper == 0;
        if (!e.applicable) {
            e.reason = QStringLiteral("its pad(s) sit on ROUTED net(s) %1: deleting the part would "
                                      "leave copper ending on nothing — remove the tracks first "
                                      "(PCBTRACKDEL) and re-run ECODIFF")
                           .arg(firstN(routed, 4).join(QStringLiteral(", ")));
        } else {
            e.action = QStringLiteral("delete %1 entity(ies) of '%2' and its component table row")
                           .arg(ids.size())
                           .arg(b.ref);
        }
        push(e);
    }

    // A net difference caused ENTIRELY by a part that is itself an entry is not
    // repeated: `comp.rm:C5` already says the part goes, and the pad it drags
    // out of a net is the SAME change. Reporting it twice would make the count
    // of changes lie, and applying the part entry settles it. Nothing is hidden:
    // the suppressed ids are listed, and a net whose divergence has any other
    // cause stays an entry of its own.
    {
        QSet<QString> boardOnlyRefs;
        QSet<QString> sheetOnlyRefs;
        for (const EcoEntry& e : d.entries) {
            if (e.kind == EcoKind::ComponentRemoved)
                boardOnlyRefs.insert(upper(e.designator));
            else if (e.kind == EcoKind::ComponentAdded)
                sheetOnlyRefs.insert(upper(e.designator));
        }
        if (!boardOnlyRefs.isEmpty() || !sheetOnlyRefs.isEmpty()) {
            const auto refsOf = [](const QStringList& pads) {
                QSet<QString> out;
                for (const QString& p : pads) {
                    QString ref, pad;
                    if (splitPadText(p, &ref, &pad))
                        out.insert(upper(ref));
                }
                return out;
            };
            const auto covered = [](const QSet<QString>& refs, const QSet<QString>& known) {
                if (refs.isEmpty())
                    return true;
                for (const QString& r : refs)
                    if (!known.contains(r))
                        return false;
                return true;
            };
            QStringList dropped;
            QStringList kept;
            for (const EcoEntry& e : d.entries) {
                if (e.kind != EcoKind::NetAdded && e.kind != EcoKind::NetRemoved
                    && e.kind != EcoKind::NetChanged)
                    continue;
                bool explained = false;
                if (e.kind == EcoKind::NetRemoved)
                    explained = !e.pads.isEmpty() && covered(refsOf(e.pads), boardOnlyRefs);
                else if (e.kind == EcoKind::NetAdded)
                    explained = !e.pads.isEmpty() && covered(refsOf(e.pads), sheetOnlyRefs);
                else
                    explained = (!e.pads.isEmpty() || !e.excessPads.isEmpty())
                                && covered(refsOf(e.pads), sheetOnlyRefs)
                                && covered(refsOf(e.excessPads), boardOnlyRefs);
                (explained ? dropped : kept) << e.id;
            }
            if (!dropped.isEmpty()) {
                d.entries.erase(
                    std::remove_if(d.entries.begin(), d.entries.end(),
                                   [&dropped](const EcoEntry& e) {
                                       return dropped.contains(e.id);
                                   }),
                    d.entries.end());
                d.warnings << QStringLiteral("%1 net difference(s) not repeated here: a part entry "
                                             "already carries them — %2")
                                  .arg(dropped.size())
                                  .arg(firstN(dropped, 8).join(QLatin1Char(' ')));
            }
            (void)kept;
        }
    }

    // ------------------------------------------------------------ constraints
    // M5c's directives (pcb/Constraints.h) travel to the board as real design
    // rules — that is the part of the ECO Altium calls "transfer constraints".
    const SchConstraintSet directives = harvestSchConstraints(sheet);
    for (const SchConstraint& c : directives.items) {
        const QString kind = constraintRuleKind(c.kind);
        const QString param = constraintRuleParam(c.kind);
        if (kind.isEmpty() || param.isEmpty())
            continue;
        const QString want = ruleScopeExpression(c.targetKind, c.target);
        const DesignRule* match = nullptr;
        QString matchedSet, matchedRaw;
        if (hasDesign) {
            for (const RuleSet& set : lib.sets) {
                for (const DesignRule& r : set.rules.rules) {
                    if (r.kind.compare(kind, Qt::CaseInsensitive) != 0)
                        continue;
                    const QStringList a1 = scopeArgs(r.scope1, QStringLiteral("InNet"))
                                           + scopeArgs(r.scope1, QStringLiteral("InNetClass"))
                                           + scopeArgs(r.scope1, QStringLiteral("InComponent"));
                    const QStringList a2 = scopeArgs(r.scope2, QStringLiteral("InNet"))
                                           + scopeArgs(r.scope2, QStringLiteral("InNetClass"))
                                           + scopeArgs(r.scope2, QStringLiteral("InComponent"));
                    const bool hit = a1.contains(c.target, Qt::CaseInsensitive)
                                     || a2.contains(c.target, Qt::CaseInsensitive);
                    if (!hit)
                        continue;
                    if (!match) {
                        match = &r;
                        matchedSet = set.name;
                        matchedRaw = r.raw(param);
                    }
                }
            }
        }
        EcoEntry e;
        e.constraintKind = c.kind;
        e.targetKind = c.targetKind;
        e.target = c.target;
        e.valueMm = c.mm;
        e.valueRaw = QStringLiteral("%1mm").arg(c.mm, 0, 'f', 4);
        e.subject = QStringLiteral("%1/%2/%3").arg(c.kind, c.targetKind, c.target);
        e.designator = c.target;
        e.evidence << QStringLiteral("the schematic states %1 on %2 %3 (entity %4)")
                          .arg(QStringLiteral("%1 mm").arg(c.mm, 0, 'f', 4),
                               c.targetKind, c.target)
                          .arg(static_cast<qulonglong>(c.entity));
        if (!match) {
            e.kind = EcoKind::ConstraintAdded;
            e.evidence << QStringLiteral("the board has no %1 rule scoped on that subject").arg(kind);
            e.applicable = true;
            e.action = QStringLiteral("add the board rule %1 = %2 (scope %3) to the set '%4'")
                           .arg(param, e.valueRaw, want, QLatin1String(kEcoSetName));
        } else {
            const RuleParam* p = match->param(param);
            const double current = p ? p->mm : 0.0;
            if (std::abs(current - c.mm) < 1e-6)
                continue; // the two sides agree: no change, no entry
            e.kind = EcoKind::ConstraintChanged;
            e.evidence << QStringLiteral("the board rule '%1' (set '%2') states %3 = %4")
                              .arg(match->name, matchedSet, param,
                                   p ? p->raw : QStringLiteral("(absent)"));
            e.applicable = true;
            e.action = QStringLiteral("set %1 of the board rule '%2' (set '%3'): %4 → %5")
                           .arg(param, match->name, matchedSet,
                                p ? p->raw : QStringLiteral("(absent)"), e.valueRaw);
        }
        push(e);
    }

    std::sort(d.entries.begin(), d.entries.end(), [](const EcoEntry& a, const EcoEntry& b) {
        if (a.kind != b.kind)
            return a.kind < b.kind;
        return a.id < b.id;
    });
    return d;
}

// ================================================================== the report

QString ecoDiffToText(const EcoDiff& diff)
{
    QStringList out;
    out << QStringLiteral("ECO DIFF — sheet %1 ↔ board %2").arg(diff.sheetLabel, diff.boardLabel)
        << QStringLiteral("  %1 component(s) on the sheet, %2 on the board · %3 net(s) vs %4")
               .arg(diff.sheetComponents)
               .arg(diff.boardComponents)
               .arg(diff.sheetNets)
               .arg(diff.boardNets);
    if (diff.entries.empty()) {
        out << QStringLiteral("  no difference: the two sides state the same parts and the same "
                              "nets");
        return out.join(QLatin1Char('\n'));
    }
    QStringList byKind;
    for (int k = 0; k < kEcoKindCount; ++k) {
        const EcoKind kind = EcoKind(k);
        const int n = diff.countOf(kind);
        if (n > 0)
            byKind << QStringLiteral("%1 %2").arg(n).arg(ecoKindLabel(kind));
    }
    out << QStringLiteral("  %1 entrie(s): %2").arg(int(diff.entries.size()))
               .arg(byKind.join(QStringLiteral(", ")))
        << QStringLiteral("  %1 applicable as it stands · %2 pending · %3 applied · %4 refused · %5 "
                          "skipped")
               .arg(diff.applicableCount())
               .arg(diff.countOf(EcoState::Pending))
               .arg(diff.countOf(EcoState::Applied))
               .arg(diff.countOf(EcoState::Refused))
               .arg(diff.countOf(EcoState::Skipped))
        << QStringLiteral("  one entry = one change; `ECO APPLY <id> …` applies those, one "
                          "transaction each, `ECO SKIP <id>` drops them, `ECO` reprints the "
                          "statuses");
    for (const EcoEntry& e : diff.entries) {
        QString line = QStringLiteral("  [%1] %2").arg(QLatin1String(ecoStateId(e.state)), e.id);
        while (line.size() < 46)
            line += QLatin1Char(' ');
        if (e.applicable)
            line += QStringLiteral("will ") + e.action;
        else
            line += QStringLiteral("cannot: ") + e.reason;
        if (!e.outcome.isEmpty())
            line += QStringLiteral(" · ") + e.outcome;
        out << line;
        // Evidence is printed where it decides something (a refusal) or where the
        // entry is a rename / a change, whose members are what a human checks.
        const bool showEvidence = !e.applicable || e.kind == EcoKind::NetRenamed
                                  || e.kind == EcoKind::NetChanged
                                  || e.kind == EcoKind::DesignatorChanged;
        if (showEvidence)
            for (const QString& ev : e.evidence)
                out << QStringLiteral("        %1").arg(ev);
    }
    for (const QString& w : diff.warnings)
        out << QStringLiteral("  note: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

QJsonObject ecoDiffToJson(const EcoDiff& diff)
{
    QJsonArray entries;
    for (const EcoEntry& e : diff.entries) {
        QJsonObject o{
            {QStringLiteral("id"), e.id},
            {QStringLiteral("kind"), QLatin1String(ecoKindId(e.kind))},
            {QStringLiteral("subject"), e.subject},
            {QStringLiteral("state"), QLatin1String(ecoStateId(e.state))},
            {QStringLiteral("applicable"), e.applicable},
            {QStringLiteral("action"), e.action},
            {QStringLiteral("reason"), e.reason},
            {QStringLiteral("outcome"), e.outcome},
            {QStringLiteral("evidence"), QJsonArray::fromStringList(e.evidence)},
        };
        if (!e.designator.isEmpty())
            o[QStringLiteral("designator")] = e.designator;
        if (!e.oldDesignator.isEmpty())
            o[QStringLiteral("oldDesignator")] = e.oldDesignator;
        if (!e.net.isEmpty())
            o[QStringLiteral("net")] = e.net;
        if (!e.sheetNet.isEmpty())
            o[QStringLiteral("sheetNet")] = e.sheetNet;
        if (!e.pads.isEmpty())
            o[QStringLiteral("pads")] = QJsonArray::fromStringList(e.pads);
        if (!e.excessPads.isEmpty())
            o[QStringLiteral("excessPads")] = QJsonArray::fromStringList(e.excessPads);
        if (!e.constraintKind.isEmpty()) {
            o[QStringLiteral("constraint")] = QJsonObject{
                {QStringLiteral("kind"), e.constraintKind},
                {QStringLiteral("targetKind"), e.targetKind},
                {QStringLiteral("target"), e.target},
                {QStringLiteral("mm"), e.valueMm},
                {QStringLiteral("raw"), e.valueRaw},
            };
        }
        entries.append(o);
    }
    QJsonObject counts;
    for (int k = 0; k < kEcoKindCount; ++k)
        counts[QLatin1String(ecoKindId(EcoKind(k)))] = diff.countOf(EcoKind(k));
    return QJsonObject{
        {QStringLiteral("sheet"), diff.sheetLabel},
        {QStringLiteral("board"), diff.boardLabel},
        {QStringLiteral("sheetComponents"), diff.sheetComponents},
        {QStringLiteral("boardComponents"), diff.boardComponents},
        {QStringLiteral("sheetNets"), diff.sheetNets},
        {QStringLiteral("boardNets"), diff.boardNets},
        {QStringLiteral("entries"), int(diff.entries.size())},
        {QStringLiteral("applicable"), diff.applicableCount()},
        {QStringLiteral("counts"), counts},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(diff.warnings)},
        {QStringLiteral("changes"), entries},
    };
}

// =================================================================== the apply

namespace {

// Sets one tag on an entity, journaled (beginModify / endModify), and reports
// whether the value actually changed.
bool setTag(Document& doc, EntityId id, const QString& key, const QJsonValue& value)
{
    Entity* e = doc.entity(id);
    if (!e)
        return false;
    if (e->extra().value(key) == value)
        return false;
    Entity* live = doc.beginModify(id);
    if (!live)
        return false;
    live->setExtraValue(key, value);
    doc.endModify(id);
    return true;
}

// The pads named by an entry, resolved on the board as it is NOW. A refusal
// names the spelling the entry used rather than an internal EntityId.
bool resolvePads(const Document& board, const QStringList& pads, std::vector<EntityId>* out,
                 QString* error)
{
    for (const QString& text : pads) {
        QString ref, pad;
        if (!splitPadText(text, &ref, &pad)) {
            *error = QStringLiteral("'%1' is not a <designator>.<pad> pair").arg(text);
            return false;
        }
        const EntityId id = boardPadEntity(board, ref, pad);
        if (id == kInvalidEntityId) {
            *error = QStringLiteral("the board has no pad %1 (the part is not there, or its pad is "
                                    "named differently)")
                         .arg(text);
            return false;
        }
        out->push_back(id);
    }
    return true;
}

bool applyNetAdded(Document& board, EcoEntry& e, QString* error)
{
    if (e.pads.isEmpty()) {
        *error = QStringLiteral("the net names no pad on the schematic: nothing to assign");
        return false;
    }
    std::vector<EntityId> ids;
    if (!resolvePads(board, e.pads, &ids, error))
        return false;
    for (int i = 0; i < int(ids.size()); ++i) {
        const QString other =
            board.entity(ids[size_t(i)])->extra().value(QStringLiteral("pcb.net")).toString();
        if (!other.isEmpty() && other != e.subject) {
            *error = QStringLiteral("pad %1 already carries net '%2'")
                         .arg(e.pads.at(i), other);
            return false;
        }
    }
    TransactionScope tx(board, QStringLiteral("ECO net.add %1").arg(e.subject));
    int changed = 0;
    for (const EntityId id : ids)
        if (setTag(board, id, QStringLiteral("pcb.net"), e.subject))
            ++changed;
    tx.commit();
    e.outcome = QStringLiteral("net '%1' assigned to %2 pad(s)").arg(e.subject).arg(changed);
    return true;
}

bool applyNetRemoved(Document& board, EcoEntry& e, QString* error)
{
    std::vector<EntityId> pads;
    if (!e.pads.empty() && !resolvePads(board, e.pads, &pads, error))
        return false;
    // Copper is the refusal reason, and it is re-measured now: the diff may be
    // older than the routing.
    for (const EntityId id : board.drawOrder()) {
        const Entity* en = board.entity(id);
        if (!en)
            continue;
        if (en->extra().value(QStringLiteral("pcb.net")).toString() != e.net)
            continue;
        if (en->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("pad"))
            continue;
        *error = QStringLiteral("the net is ROUTED: copper still carries it — remove the tracks "
                                "first (PCBTRACKDEL)");
        return false;
    }
    TransactionScope tx(board, QStringLiteral("ECO net.rm %1").arg(e.net));
    int changed = 0;
    for (const EntityId id : pads)
        if (setTag(board, id, QStringLiteral("pcb.net"), QString()))
            ++changed;
    tx.commit();
    e.outcome = QStringLiteral("net '%1' cleared off %2 pad(s)").arg(e.net).arg(changed);
    return true;
}

bool applyNetRenamed(Document& board, EcoEntry& e, QString* error)
{
    if (e.net.isEmpty() || e.sheetNet.isEmpty()) {
        *error = QStringLiteral("the entry does not name both spellings");
        return false;
    }
    // A design rule scoped on the old name would be silently re-targeted.
    if (!board.pcbDesign().isEmpty()) {
        NetClassSet classes;
        RuleLibrary lib;
        ClearanceMatrix matrix;
        pcbDesignFromJson(board.pcbDesign(), classes, lib, matrix);
        for (const RuleSet& set : lib.sets)
            for (const DesignRule& r : set.rules.rules)
                for (const QString& expr : {r.scope1, r.scope2})
                    if (scopeArgs(expr, QStringLiteral("InNet")).contains(e.net, Qt::CaseInsensitive)) {
                        *error = QStringLiteral("design rule '%1' (set '%2') is scoped InNet('%3'): "
                                                "renaming would silently re-target it")
                                     .arg(r.name, set.name, e.net);
                        return false;
                    }
    }
    std::vector<EntityId> targets;
    for (const EntityId id : board.drawOrder()) {
        const Entity* en = board.entity(id);
        if (!en)
            continue;
        if (en->extra().value(QStringLiteral("pcb.net")).toString() == e.net)
            targets.push_back(id);
    }
    if (targets.empty()) {
        *error = QStringLiteral("no entity carries net '%1' any more").arg(e.net);
        return false;
    }
    TransactionScope tx(board, QStringLiteral("ECO net.ren %1").arg(e.net));
    for (const EntityId id : targets)
        setTag(board, id, QStringLiteral("pcb.net"), e.sheetNet);
    tx.commit();
    e.outcome = QStringLiteral("'%1' → '%2' on %3 object(s)")
                    .arg(e.net, e.sheetNet)
                    .arg(int(targets.size()));
    return true;
}

bool applyNetChanged(Document& board, EcoEntry& e, QString* error)
{
    if (e.pads.empty()) {
        e.outcome = QStringLiteral("nothing to assign: every pad of the net is already on the "
                                   "board");
        return true;
    }
    std::vector<EntityId> ids;
    if (!resolvePads(board, e.pads, &ids, error))
        return false;
    for (int i = 0; i < int(ids.size()); ++i) {
        const QString other =
            board.entity(ids[size_t(i)])->extra().value(QStringLiteral("pcb.net")).toString();
        if (!other.isEmpty() && other != e.net) {
            *error = QStringLiteral("pad %1 now carries net '%2'").arg(e.pads.at(i), other);
            return false;
        }
    }
    TransactionScope tx(board, QStringLiteral("ECO net.chg %1").arg(e.net));
    int changed = 0;
    for (const EntityId id : ids)
        if (setTag(board, id, QStringLiteral("pcb.net"), e.net))
            ++changed;
    tx.commit();
    e.outcome = QStringLiteral("%1 pad(s) joined net '%2'").arg(changed).arg(e.net);
    return true;
}

bool applyComponentRemoved(Document& board, EcoEntry& e, QString* error)
{
    if (e.designator.isEmpty()) {
        *error = QStringLiteral("the entry names no designator");
        return false;
    }
    // ROUTED copper is the refusal reason, re-measured now.
    for (const EntityId id : board.drawOrder()) {
        const Entity* en = board.entity(id);
        if (!en)
            continue;
        if (en->extra().value(QStringLiteral("pcb.comp")).toString() != e.designator)
            continue;
        if (en->extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        const QString net = en->extra().value(QStringLiteral("pcb.net")).toString();
        if (net.isEmpty())
            continue;
        int copper = 0;
        for (const EntityId other : board.drawOrder()) {
            const Entity* o = board.entity(other);
            if (!o)
                continue;
            if (o->extra().value(QStringLiteral("pcb.net")).toString() != net)
                continue;
            if (o->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("pad"))
                continue;
            ++copper;
        }
        if (copper > 0) {
            *error = QStringLiteral("net '%1' is routed (%2 copper object(s)): delete the tracks "
                                    "first and re-run ECODIFF")
                         .arg(net)
                         .arg(copper);
            return false;
        }
    }
    const std::vector<EntityId> ids = entitiesOf(board, e.designator);
    if (ids.empty()) {
        *error = QStringLiteral("the board draws no part '%1' any more").arg(e.designator);
        return false;
    }
    TransactionScope tx(board, QStringLiteral("ECO comp.rm %1").arg(e.designator));
    int removed = 0;
    for (const EntityId id : ids)
        if (board.removeEntity(id))
            ++removed;
    // The component table row goes with the part, or the next export would
    // write a component whose copper is gone.
    if (board.hasPcbComponents()) {
        QJsonObject table = board.pcbComponents();
        QJsonArray rows = table.value(QStringLiteral("components")).toArray();
        QJsonArray kept;
        for (const QJsonValue& v : rows) {
            if (v.toObject().value(QStringLiteral("designator")).toString() == e.designator)
                continue;
            kept.append(v);
        }
        table[QStringLiteral("components")] = kept;
        board.setPcbComponents(table);
    }
    tx.commit();
    e.outcome = QStringLiteral("%1 entity(ies) of '%2' deleted with its table row")
                    .arg(removed)
                    .arg(e.designator);
    return true;
}

bool applyDesignatorChanged(Document& board, EcoEntry& e, QString* error)
{
    if (e.oldDesignator.isEmpty() || e.designator.isEmpty()) {
        *error = QStringLiteral("the entry does not name both designators");
        return false;
    }
    const std::vector<EntityId> ids = entitiesOf(board, e.oldDesignator);
    if (ids.empty()) {
        *error = QStringLiteral("the board draws no part '%1' any more").arg(e.oldDesignator);
        return false;
    }
    TransactionScope tx(board,
                        QStringLiteral("ECO comp.desig %1").arg(e.oldDesignator));
    int retagged = 0;
    int retexted = 0;
    for (const EntityId id : ids) {
        if (setTag(board, id, QStringLiteral("pcb.comp"), e.designator))
            ++retagged;
        Entity* live = board.entity(id);
        if (!live)
            continue;
        // The designator is DRAWN (Texts6): the tag alone would make the drawing
        // and its own tags disagree.
        if (live->extra().value(QStringLiteral("pcb.text")).toString()
            != QLatin1String("designator"))
            continue;
        auto* text = dynamic_cast<TextEntity*>(live);
        if (!text || text->text() != e.oldDesignator)
            continue;
        if (Entity* mod = board.beginModify(id)) {
            static_cast<TextEntity*>(mod)->setText(e.designator);
            board.endModify(id);
            ++retexted;
        }
    }
    if (board.hasPcbComponents()) {
        QJsonObject table = board.pcbComponents();
        QJsonArray rows = table.value(QStringLiteral("components")).toArray();
        for (int i = 0; i < rows.size(); ++i) {
            QJsonObject row = rows.at(i).toObject();
            if (row.value(QStringLiteral("designator")).toString() != e.oldDesignator)
                continue;
            row[QStringLiteral("designator")] = e.designator;
            rows.replace(i, row);
        }
        table[QStringLiteral("components")] = rows;
        board.setPcbComponents(table);
    }
    tx.commit();
    e.outcome = QStringLiteral("'%1' → '%2' on %3 tag(s) and %4 designator text(s)")
                    .arg(e.oldDesignator, e.designator)
                    .arg(retagged)
                    .arg(retexted);
    return true;
}

bool applyValueChanged(Document& board, EcoEntry& e, QString* error)
{
    if (e.designator.isEmpty() || e.valueRaw.isEmpty()) {
        *error = QStringLiteral("the entry names no designator or no value");
        return false;
    }
    if (!board.hasPcbComponents()) {
        *error = QStringLiteral("the board carries no component table: there is nothing to update");
        return false;
    }
    QJsonObject table = board.pcbComponents();
    QJsonArray rows = table.value(QStringLiteral("components")).toArray();
    bool found = false;
    const QString value = e.valueRaw;
    TransactionScope tx(board, QStringLiteral("ECO val.chg %1").arg(e.designator));
    for (int i = 0; i < rows.size(); ++i) {
        QJsonObject row = rows.at(i).toObject();
        if (row.value(QStringLiteral("designator")).toString() != e.designator)
            continue;
        row[QStringLiteral("value")] = value;
        rows.replace(i, row);
        found = true;
    }
    if (!found) {
        *error = QStringLiteral("the component table has no row for '%1'").arg(e.designator);
        return false;
    }
    table[QStringLiteral("components")] = rows;
    board.setPcbComponents(table);
    tx.commit();
    e.outcome = QStringLiteral("the table's value for '%1' is now '%2'")
                    .arg(e.designator, value);
    return true;
}

bool applyConstraint(Document& board, EcoEntry& e, bool change, QString* error)
{
    if (board.pcbDesign().isEmpty()) {
        *error = QStringLiteral("the board carries no design model (open a .PcbDoc, or RULESET "
                                "IMPORT): there is no rule library to extend");
        return false;
    }
    NetClassSet classes;
    RuleLibrary lib;
    ClearanceMatrix matrix;
    pcbDesignFromJson(board.pcbDesign(), classes, lib, matrix);

    const QString kind = constraintRuleKind(e.constraintKind);
    const QString param = constraintRuleParam(e.constraintKind);
    if (kind.isEmpty() || param.isEmpty()) {
        *error = QStringLiteral("'%1' is not a constraint kind this model carries").arg(
            e.constraintKind);
        return false;
    }
    const QString scope = ruleScopeExpression(e.targetKind, e.target);

    TransactionScope tx(board, QStringLiteral("ECO %1 %2").arg(e.constraintKind, e.target));
    if (!change) {
        RuleSet* set = lib.byName(QLatin1String(kEcoSetName));
        if (!set) {
            RuleSet fresh;
            fresh.name = QLatin1String(kEcoSetName);
            int maxPriority = 0;
            for (const RuleSet& s : lib.sets)
                maxPriority = std::max(maxPriority, s.priority);
            fresh.priority = maxPriority + 1; // never outranks an imported set
            fresh.applied = true;
            fresh.source = QStringLiteral("schematic directive (ECO)");
            if (!lib.add(fresh, error))
                return false;
            set = lib.byName(QLatin1String(kEcoSetName));
        }
        DesignRule rule;
        rule.kind = kind;
        rule.name = QStringLiteral("ECO %1 %2 %3").arg(e.constraintKind, e.targetKind, e.target);
        rule.enabled = true;
        rule.priority = 1;
        rule.netScope = QStringLiteral("AnyNet");
        rule.scope1 = scope;
        rule.scope2 = QStringLiteral("All");
        rule.layerKind = QStringLiteral("SameLayer");
        rule.params.push_back(makeRuleParam(param, e.valueRaw));
        set->rules.rules.push_back(rule);
        board.setPcbDesign(pcbDesignToJson(classes, lib, matrix));
        tx.commit();
        e.outcome = QStringLiteral("rule '%1' added to set '%2' (%3 = %4)")
                        .arg(rule.name, QLatin1String(kEcoSetName), param, e.valueRaw);
        return true;
    }

    // Change: the rule that already claims this subject, the same one the diff
    // found, resolved again on the current model.
    for (RuleSet& set : lib.sets) {
        for (DesignRule& r : set.rules.rules) {
            if (r.kind.compare(kind, Qt::CaseInsensitive) != 0)
                continue;
            const QStringList a1 = scopeArgs(r.scope1, QStringLiteral("InNet"))
                                   + scopeArgs(r.scope1, QStringLiteral("InNetClass"))
                                   + scopeArgs(r.scope1, QStringLiteral("InComponent"));
            const QStringList a2 = scopeArgs(r.scope2, QStringLiteral("InNet"))
                                   + scopeArgs(r.scope2, QStringLiteral("InNetClass"))
                                   + scopeArgs(r.scope2, QStringLiteral("InComponent"));
            if (!a1.contains(e.target, Qt::CaseInsensitive)
                && !a2.contains(e.target, Qt::CaseInsensitive))
                continue;
            QString beforeRaw;
            if (!setRuleParam(lib, set.name, r.name, param, e.valueRaw, error, &beforeRaw))
                return false;
            board.setPcbDesign(pcbDesignToJson(classes, lib, matrix));
            tx.commit();
            e.outcome = QStringLiteral("rule '%1' (set '%2'): %3 %4 → %5")
                            .arg(r.name, set.name, param,
                                 beforeRaw.isEmpty() ? QStringLiteral("(absent)") : beforeRaw,
                                 e.valueRaw);
            return true;
        }
    }
    *error = QStringLiteral("no %1 rule claims '%2' any more — re-run ECODIFF").arg(kind, e.target);
    return false;
}

// comp.add: the part is POURED onto the board from the pattern the sheet names,
// read anew out of the library (the diff's snapshot is not trusted, the board is
// not assumed). The pour is pcb/FootprintLib.cpp's — the same one `FOOTPRINT`
// runs — so the pads, the contour, the designator text and the Components6 row
// are exactly what a placed part has, and ONE transaction holds the lot: UNDO
// takes the whole part back.
bool applyComponentAdded(Document& board, EcoEntry& e, const EcoGeometry* geometry, QString* error)
{
    if (!geometry || !geometry->loaded) {
        *error = QStringLiteral("no footprint library is loaded in this session: name one "
                                "(`ECODIFF <sch> LIB <file.PcbLib|.IntLib>`) — its pads travel "
                                "with it, no board document carries them");
        return false;
    }
    const PcbLibFootprint* fp = geometry->find(e.footprint);
    if (!fp) {
        *error = QStringLiteral("the library '%1' no longer resolves '%2' — re-run ECODIFF")
                     .arg(geometry->path, e.footprint);
        return false;
    }
    if (!entitiesOf(board, e.designator).empty()) {
        *error = QStringLiteral("the board already draws a part '%1' — re-run ECODIFF")
                     .arg(e.designator);
        return false;
    }

    FootprintPlacement pl;
    pl.name = fp->name;
    pl.position = e.position;
    pl.rotationDeg = e.rotationDeg;
    pl.designator = e.designator;

    TransactionScope tx(board, QStringLiteral("ECO comp.add %1").arg(e.designator));
    const FootprintInsertResult r = insertPcbLibFootprint(board, *fp, pl);
    if (!r.ok) {
        *error = r.error;
        return false;
    }
    tx.commit();

    const QString where = QStringLiteral("(%1,%2) rot %3")
                              .arg(e.position.x, 0, 'f', 3)
                              .arg(e.position.y, 0, 'f', 3)
                              .arg(e.rotationDeg, 0, 'f', 1);
    e.outcome = QStringLiteral("'%1' poured from '%2' of '%3' at %4: %5 pad(s), %6 entities on "
                              "the board, ONE transaction (UNDO takes it back). Its pads carry no "
                              "net: re-run ECODIFF for the net.add entries that connect it")
                    .arg(r.designator, fp->name, geometry->path, where)
                    .arg(int(r.pads.size()))
                    .arg(r.entities);
    for (const QString& n : r.notes)
        e.evidence << n;
    return true;
}

} // namespace

bool applyEcoEntry(Document& board, EcoEntry& entry, QString* error, const EcoGeometry* geometry)
{
    QString local;
    QString* err = error ? error : &local;
    err->clear();

    if (entry.state == EcoState::Applied) {
        *err = QStringLiteral("'%1' is already applied in this session").arg(entry.id);
        return false;
    }
    if (entry.state == EcoState::Skipped) {
        *err = QStringLiteral("'%1' was skipped: a skipped entry is not applied by this session — "
                              "re-run ECODIFF to get it back").arg(entry.id);
        return false;
    }
    if (!entry.applicable) {
        *err = entry.reason.isEmpty() ? QStringLiteral("this entry cannot be applied")
                                     : entry.reason;
        entry.state = EcoState::Refused;
        entry.outcome = QStringLiteral("refused: ") + *err;
        return false;
    }

    bool ok = false;
    switch (entry.kind) {
    case EcoKind::NetAdded:
        ok = applyNetAdded(board, entry, err);
        break;
    case EcoKind::NetRemoved:
        ok = applyNetRemoved(board, entry, err);
        break;
    case EcoKind::NetRenamed:
        ok = applyNetRenamed(board, entry, err);
        break;
    case EcoKind::NetChanged:
        ok = applyNetChanged(board, entry, err);
        break;
    case EcoKind::ComponentRemoved:
        ok = applyComponentRemoved(board, entry, err);
        break;
    case EcoKind::ComponentAdded:
        ok = applyComponentAdded(board, entry, geometry, err);
        break;
    case EcoKind::FootprintChanged:
        *err = entry.reason.isEmpty()
                   ? QStringLiteral("this change has no board-side gesture: it would need a "
                                    "footprint, which no document here carries")
                   : entry.reason;
        break;
    case EcoKind::DesignatorChanged:
        ok = applyDesignatorChanged(board, entry, err);
        break;
    case EcoKind::ValueChanged:
        ok = applyValueChanged(board, entry, err);
        break;
    case EcoKind::ConstraintAdded:
        ok = applyConstraint(board, entry, false, err);
        break;
    case EcoKind::ConstraintChanged:
        ok = applyConstraint(board, entry, true, err);
        break;
    }

    if (ok) {
        entry.state = EcoState::Applied;
        if (entry.outcome.isEmpty())
            entry.outcome = QStringLiteral("done");
    } else {
        entry.state = EcoState::Refused;
        entry.outcome = QStringLiteral("refused: ") + *err;
    }
    return ok;
}

} // namespace pcb
} // namespace viki
