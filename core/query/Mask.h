#pragma once

#include <vector>

#include <QJsonArray>
#include <QString>

#include "doc/Document.h"

// The Mask, as Altium's filter has it: a query's result can DIM the rest of the
// drawing and take it out of editing reach. Two properties are what make it a
// usable state rather than a rendering trick:
//
//   * it is REVERSIBLE and HASHABLE — visibilityDigest() is a sha256 over the
//     whole document's visibility state (id · layer visibility · masked ·
//     attenuation); applying a mask moves it, clearing the mask brings it back
//     to the exact same value. That round trip is the proof asked for by M4.
//   * it is NON-EDITABLE — MaskState::editable() is what SELECT / ERASE and the
//     canvas hit-test consult, so a masked object is out of reach until the
//     mask is lifted. Dimming alone would be a lie.
namespace viki {
namespace query {

// What the GUI paints a masked object with (Altium dims, it does not hide).
constexpr double kMaskAlpha = 0.30;

class MaskState {
public:
    bool isEmpty() const { return m_ids.empty(); }
    size_t size() const { return m_ids.size(); }
    // Sorted, de-duplicated: two masks built in different orders hash the same.
    const std::vector<EntityId>& ids() const { return m_ids; }

    void set(std::vector<EntityId> ids);
    void clear() { m_ids.clear(); }
    bool masked(EntityId id) const;
    bool editable(EntityId id) const { return !masked(id); }

private:
    std::vector<EntityId> m_ids;
};

// sha256 of the document's visibility state under `mask`, entity by entity in
// draw order. Empty masks on the same document always agree; a mask that hides
// nothing visible still changes it (the state IS the mask).
QString visibilityDigest(const Document& doc, const MaskState& mask);

} // namespace query
} // namespace viki
