#include "pcb/CrossSelect.h"

#include <algorithm>
#include <map>

#include <QCryptographicHash>
#include <QJsonObject>

#include "pcb/Connectivity.h"
#include "sch/Netlist.h"

namespace viki {
namespace pcb {
namespace {

// Case-insensitive first, case-sensitive as a tiebreak, so the order is total
// and stable regardless of the input order.
bool refLess(const QString& a, const QString& b)
{
    const int ci = QString::compare(a, b, Qt::CaseInsensitive);
    return ci == 0 ? QString::compare(a, b) < 0 : ci < 0;
}

} // namespace

std::vector<BoardComponent> boardComponents(const Document& doc)
{
    std::map<QString, BoardComponent> byRef; // keyed for lookup, emitted sorted
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString ref = x.value(QStringLiteral("pcb.comp")).toString();
        if (ref.isEmpty())
            continue;
        BoardComponent& c = byRef[ref];
        c.ref = ref;
        c.entities.push_back(id);
        if (x.value(QStringLiteral("pcb.role")).toString() == QLatin1String("pad")) {
            ++c.pads;
            c.padBounds.expand(e->bounds());
            const QString net = x.value(QStringLiteral("pcb.net")).toString();
            if (!net.isEmpty() && !c.nets.contains(net))
                c.nets.push_back(net);
        }
    }

    std::vector<BoardComponent> out;
    out.reserve(byRef.size());
    for (auto& kv : byRef) {
        BoardComponent& c = kv.second;
        c.anchor = c.padBounds.isValid() ? c.padBounds.center() : Vec2d{0.0, 0.0};
        c.nets.sort(Qt::CaseInsensitive);
        out.push_back(std::move(c));
    }
    std::sort(out.begin(), out.end(),
              [](const BoardComponent& a, const BoardComponent& b) { return refLess(a.ref, b.ref); });
    return out;
}

const BoardComponent* findComponent(const std::vector<BoardComponent>& all, const QString& ref)
{
    for (const BoardComponent& c : all) {
        if (c.ref == ref)
            return &c;
    }
    return nullptr;
}

void CrossSelection::set(const QStringList& refs)
{
    m_refs.clear();
    for (const QString& r : refs) {
        const QString t = r.trimmed();
        if (!t.isEmpty() && !m_refs.contains(t))
            m_refs.push_back(t);
    }
}

QStringList CrossSelection::sortedRefs() const
{
    QStringList s = m_refs;
    std::sort(s.begin(), s.end(), refLess);
    return s;
}

QString CrossSelection::digest() const
{
    if (m_refs.isEmpty())
        return QString();
    // One line per designator, in selection order: the trailing newline keeps
    // {"AB"} and {"A","B"} from hashing alike.
    QByteArray text;
    for (const QString& r : m_refs) {
        text += r.toUtf8();
        text += '\n';
    }
    return QString::fromLatin1(QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex());
}

QStringList designatorsOf(const Document& doc, const std::vector<EntityId>& ids)
{
    QStringList out;
    for (const EntityId id : ids) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString ref = e->extra().value(QStringLiteral("sch.comp")).toString();
        if (!ref.isEmpty() && !out.contains(ref))
            out.push_back(ref);
    }
    return out;
}

// --------------------------------------------------------------- E5 — the link

DocSide sideFromDocKey(const QString& key)
{
    // Paired with modeDocKey() below: one table in each direction, both in this
    // file. A foreign/legacy key is not a side — the caller falls back to tags.
    if (key == QLatin1String(modeDocKey(DocSide::Sheet)))
        return DocSide::Sheet;
    if (key == QLatin1String(modeDocKey(DocSide::Board)))
        return DocSide::Board;
    return DocSide::None;
}

DocSide sideOf(const Document& doc)
{
    // A declared kind (a document born from File > New Schematic/PCB, or one
    // read back from a .vkd) says what the document IS even while it is EMPTY.
    // The tag inference below stays the source for every older document and
    // every import, which names its side through the `sch.*` / `pcb.*` tags.
    // One reader, so no second mode model can drift from this one.
    if (const DocSide declared = sideFromDocKey(doc.docKind()); declared != DocSide::None)
        return declared;
    bool sch = false;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        for (auto it = e->extra().begin(); it != e->extra().end(); ++it) {
            if (it.key().startsWith(QLatin1String("pcb.")))
                return DocSide::Board; // copper wins: a board carrying annotations is still a board
            if (it.key().startsWith(QLatin1String("sch.")))
                sch = true;
        }
    }
    return sch ? DocSide::Sheet : DocSide::None;
}

const char* sideName(DocSide side)
{
    switch (side) {
    case DocSide::Sheet:
        return "sheet";
    case DocSide::Board:
        return "board";
    default:
        return "none";
    }
}

QString modeLabel(DocSide side, bool is3d)
{
    // The side's own word first, then the pane. A drawing is neither a sheet nor
    // a board — calling it "PCB" (what the canvas caption used to do for
    // anything that was not a sheet) is the kind of label that makes a reader
    // distrust the whole readout.
    QString base;
    switch (side) {
    case DocSide::Sheet:
        base = QStringLiteral("SCHÉMA");
        break;
    case DocSide::Board:
        base = QStringLiteral("PCB");
        break;
    default:
        base = QStringLiteral("DESSIN");
        break;
    }
    return is3d ? QStringLiteral("3D — %1").arg(base) : base;
}

const char* modeDocKey(DocSide side)
{
    switch (side) {
    case DocSide::Sheet:
        return "schematic";
    case DocSide::Board:
        return "pcb";
    default:
        return "drawing";
    }
}

QString componentOfEntity(const Document& doc, EntityId id)
{
    const Entity* e = doc.entity(id);
    if (!e)
        return QString();
    const QJsonObject& x = e->extra();
    const QString sch = x.value(QStringLiteral("sch.comp")).toString();
    if (!sch.isEmpty())
        return sch;
    return x.value(QStringLiteral("pcb.comp")).toString();
}

std::vector<EntityId> entitiesOfComponent(const Document& doc, const QString& ref)
{
    std::vector<EntityId> out;
    if (ref.isEmpty())
        return out;
    for (const EntityId id : doc.drawOrder()) {
        if (componentOfEntity(doc, id) == ref)
            out.push_back(id);
    }
    return out;
}

QStringList drawingRefs(const Document& doc)
{
    QStringList out;
    for (const EntityId id : doc.drawOrder()) {
        const QString ref = componentOfEntity(doc, id);
        if (!ref.isEmpty() && !out.contains(ref))
            out.push_back(ref);
    }
    std::sort(out.begin(), out.end(), refLess);
    return out;
}

namespace {

// Hyphens and underscores are the same stroke to a draughtsman and a different
// byte to a lookup: the S5M0 sheet writes VREG-5V where the board writes
// VREG_5V. Normalising is only ever used to EXPLAIN a gap, never to make one
// disappear.
QString looseRef(const QString& ref)
{
    return QString(ref).toUpper().replace(QLatin1Char('-'), QLatin1Char('_'));
}

} // namespace

LinkGap linkGap(const Document& sheet, const Document& board)
{
    LinkGap g;
    const QStringList refs = drawingRefs(sheet);
    const QStringList boardRefs = drawingRefs(board);
    g.sheetRefs = int(refs.size());
    g.boardRefs = int(boardRefs.size());
    for (const QString& r : refs) {
        if (boardRefs.contains(r))
            ++g.matched;
        else
            g.sheetOnly.push_back(r);
    }
    for (const QString& r : boardRefs) {
        if (!refs.contains(r))
            g.boardOnly.push_back(r);
    }
    for (const QString& s : g.sheetOnly) {
        for (const QString& b : g.boardOnly) {
            if (looseRef(s) == looseRef(b))
                g.nearMisses.push_back(LinkGapPair{s, b});
        }
    }
    return g;
}

namespace {

// Exact match, else a UNIQUE case-insensitive match; never a guess between two
// candidates.
int pickByName(const QStringList& names, const QString& wanted)
{
    const int exact = names.indexOf(wanted);
    if (exact >= 0)
        return exact;
    int hit = -1;
    for (int i = 0; i < names.size(); ++i) {
        if (QString::compare(names.at(i), wanted, Qt::CaseInsensitive) == 0) {
            if (hit >= 0)
                return -1; // ambiguous: two spellings, no answer
            hit = i;
        }
    }
    return hit;
}

} // namespace

NetHit netOnSheet(const Document& sheet, const QString& name)
{
    NetHit hit;
    const sch::Netlist nl = sch::buildNetlist(sheet);
    QStringList names;
    names.reserve(int(nl.nets.size()));
    for (const sch::NetEntry& n : nl.nets)
        names.push_back(n.name);
    const int index = pickByName(names, name);
    if (index < 0)
        return hit;
    const sch::NetEntry& n = nl.nets[size_t(index)];
    hit.name = n.name;
    hit.found = true;
    hit.wires = int(n.wires.size());
    hit.pins = int(n.pins.size());
    for (const EntityId id : n.wires) {
        if (std::find(hit.entities.begin(), hit.entities.end(), id) == hit.entities.end())
            hit.entities.push_back(id);
    }
    for (const sch::NetPin& p : n.pins) {
        if (p.entity == kInvalidEntityId)
            continue;
        if (std::find(hit.entities.begin(), hit.entities.end(), p.entity) == hit.entities.end())
            hit.entities.push_back(p.entity);
    }
    return hit;
}

NetHit netOnBoard(const Document& board, const QString& name)
{
    NetHit hit;
    // The counts come from the SAME builder NETLIST PCB prints, so the numbers
    // under a highlight and the numbers in the report are the same numbers by
    // construction rather than by agreement.
    const Connectivity c = buildConnectivity(board);
    QStringList names;
    names.reserve(int(c.nets.size()));
    for (const NetNode& n : c.nets)
        names.push_back(n.name);
    const int index = pickByName(names, name);
    if (index < 0)
        return hit;
    const NetNode& node = c.nets[size_t(index)];
    hit.name = node.name;
    hit.found = true;
    hit.pads = int(node.pads.size());
    hit.copper = node.copper();

    // The highlighted entities follow buildConnectivity's counting rules: a
    // pad on the net, and a copper object on the net. Board text and a pour's
    // holes are drawn but are not conductors, so they are not highlighted.
    for (const EntityId id : board.drawOrder()) {
        const Entity* e = board.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.net")).toString() != node.name)
            continue;
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (role == QLatin1String("designator") || role == QLatin1String("comment")
            || role == QLatin1String("text") || role == QLatin1String("region_hole"))
            continue;
        if (role.isEmpty())
            continue;
        hit.entities.push_back(id);
    }
    return hit;
}

BBox2d boundsOfEntities(const Document& doc, const std::vector<EntityId>& ids)
{
    BBox2d box;
    for (const EntityId id : ids) {
        const Entity* e = doc.entity(id);
        if (e)
            box.expand(e->bounds());
    }
    return box;
}

QString netOfEntity(const Document& doc, EntityId id)
{
    const Entity* e = doc.entity(id);
    if (!e)
        return QString();
    const QJsonObject& x = e->extra();
    const QString pcbNet = x.value(QStringLiteral("pcb.net")).toString();
    if (!pcbNet.isEmpty())
        return pcbNet;
    const QString role = x.value(QStringLiteral("sch.role")).toString();
    if (role == QLatin1String("netlabel") || role == QLatin1String("powerport")
        || role == QLatin1String("port") || role == QLatin1String("sheetentry")) {
        return x.value(QStringLiteral("sch.name")).toString();
    }
    if (role.isEmpty())
        return QString();
    // A conductor: the netlist's union-find is the only thing that knows which
    // node this wire (or this pin) landed on.
    const sch::Netlist nl = sch::buildNetlist(doc);
    for (const sch::NetEntry& n : nl.nets) {
        for (const EntityId w : n.wires) {
            if (w == id)
                return n.name;
        }
        for (const sch::NetPin& p : n.pins) {
            if (p.entity == id)
                return n.name;
        }
    }
    return QString();
}

LinkPick linkPick(const Document& doc, EntityId id)
{
    LinkPick out;
    const Entity* e = doc.entity(id);
    if (!e)
        return out;
    const QJsonObject& x = e->extra();
    const QString role = x.value(QStringLiteral("sch.role")).toString();
    const QString ref = componentOfEntity(doc, id);
    if (role == QLatin1String("pin") || role == QLatin1String("designator")
        || role == QLatin1String("parameter") || role == QLatin1String("text")) {
        // A symbol's own parts: the part is what the gesture means.
        if (!ref.isEmpty()) {
            out.target = LinkTarget::Component;
            out.ref = ref;
        }
        return out;
    }
    const QString net = netOfEntity(doc, id);
    if (!net.isEmpty()) {
        out.target = LinkTarget::Net;
        out.net = net;
        return out;
    }
    if (!ref.isEmpty()) {
        out.target = LinkTarget::Component;
        out.ref = ref;
    }
    return out;
}

} // namespace pcb
} // namespace viki
