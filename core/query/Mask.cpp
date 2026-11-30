#include "query/Mask.h"

#include <algorithm>

#include <QCryptographicHash>

namespace viki {
namespace query {

void MaskState::set(std::vector<EntityId> ids)
{
    m_ids = std::move(ids);
    std::sort(m_ids.begin(), m_ids.end());
    m_ids.erase(std::unique(m_ids.begin(), m_ids.end()), m_ids.end());
}

bool MaskState::masked(EntityId id) const
{
    return std::binary_search(m_ids.begin(), m_ids.end(), id);
}

QString visibilityDigest(const Document& doc, const MaskState& mask)
{
    // One line per entity, in draw order: the state a user sees. Bounded
    // formatting (no locale, no float noise) so the digest is stable across
    // machines — attenuation is an integer percentage.
    QByteArray text;
    text.reserve(int(doc.drawOrder().size()) * 24);
    text += QByteArray::number(mask.size());
    text += '\n';
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const Layer* layer = doc.layer(e->layerId());
        const bool visible = layer ? layer->visible : true;
        text += QByteArray::number(qlonglong(id));
        text += visible ? "|v|" : "|h|";
        text += mask.masked(id) ? 'm' : '-';
        text += '\n';
    }
    return QString::fromLatin1(
        QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex());
}

} // namespace query
} // namespace viki
