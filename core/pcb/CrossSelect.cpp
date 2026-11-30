#include "pcb/CrossSelect.h"

#include <algorithm>
#include <map>

#include <QCryptographicHash>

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

} // namespace pcb
} // namespace viki
