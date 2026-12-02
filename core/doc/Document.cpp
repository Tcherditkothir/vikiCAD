#include "Document.h"

#include <algorithm>
#include <cassert>

#include "EntityFactory.h"

namespace viki {

Document::Document()
{
    Layer layer0;
    layer0.id = 0;
    layer0.name = QStringLiteral("0");
    layer0.rgb = 0xFFFFFF;
    m_layers.push_back(layer0);
}

Entity* Document::entity(EntityId id)
{
    const auto it = m_entities.find(id);
    return it == m_entities.end() ? nullptr : it->second.get();
}

const Entity* Document::entity(EntityId id) const
{
    const auto it = m_entities.find(id);
    return it == m_entities.end() ? nullptr : it->second.get();
}

BBox2d Document::extents() const
{
    BBox2d box;
    for (const auto& [id, e] : m_entities)
        if (!e->isInfinite())
            box.expand(entityBounds(*e));
    return box;
}

EntityId Document::addEntity(std::unique_ptr<Entity> entity)
{
    assert(m_openTransaction && "addEntity requires an open transaction");
    const EntityId id = m_nextId++;
    entity->m_id = id;
    // Commands leave the layer at 0; new entities land on the current layer.
    if (entity->layerId() == 0 && m_currentLayer != 0)
        entity->setLayerId(m_currentLayer);

    Change change;
    change.kind = Change::Kind::Added;
    change.id = id;
    change.after = entity->toJson();
    change.index = int(m_drawOrder.size()); // where it lands in the draw order
    m_openTransaction->changes.push_back(std::move(change));

    m_entities.emplace(id, std::move(entity));
    m_drawOrder.push_back(id);
    noteEntityChanged(id); // PCB-B2: the live connectivity index reads this log
    // While a sketch is open, everything drawn belongs to it. This is THE
    // single tagging choke point — commands never tag entities themselves.
    if (m_activeSketch != 0)
        m_sketchMembership[id] = m_activeSketch;
    return id;
}

bool Document::removeEntity(EntityId id)
{
    assert(m_openTransaction && "removeEntity requires an open transaction");
    const auto it = m_entities.find(id);
    if (it == m_entities.end())
        return false;

    Change change;
    change.kind = Change::Kind::Removed;
    change.id = id;
    change.before = it->second->toJson();
    // Remember the slot so undo can put it back exactly where it was.
    const auto slot = std::find(m_drawOrder.begin(), m_drawOrder.end(), id);
    change.index = slot == m_drawOrder.end() ? -1 : int(slot - m_drawOrder.begin());
    m_openTransaction->changes.push_back(std::move(change));

    m_entities.erase(it);
    m_drawOrder.erase(std::remove(m_drawOrder.begin(), m_drawOrder.end(), id),
                      m_drawOrder.end());
    noteEntityChanged(id); // removal: the index drops it by id alone
    return true;
}

Entity* Document::beginModify(EntityId id)
{
    assert(m_openTransaction && "beginModify requires an open transaction");
    Entity* e = entity(id);
    if (e)
        m_modifyBefore = e->toJson();
    return e;
}

void Document::endModify(EntityId id)
{
    Entity* e = entity(id);
    if (!e || !m_openTransaction)
        return;
    Change change;
    change.kind = Change::Kind::Modified;
    change.id = id;
    change.before = m_modifyBefore;
    change.after = e->toJson();
    m_openTransaction->changes.push_back(std::move(change));
    noteEntityChanged(id); // a rewrite can move an object to another net
}

void Document::beginTransaction(const QString& name)
{
    assert(!m_openTransaction && "nested transactions are not supported");
    m_openTransaction = std::make_unique<Transaction>();
    m_openTransaction->name = name;
}

void Document::commitTransaction()
{
    if (!m_openTransaction)
        return;
    if (!m_openTransaction->changes.empty()) {
        m_openTransaction->stateId = ++m_stateCounter;
        m_currentStateId = m_openTransaction->stateId;
        if (!m_gestureStack.empty()) {
            // Inside a gesture the step is NOT pushed: it is folded into the
            // gesture's entry, so the whole action is one Ctrl+Z (PCB-B1). The
            // change list order is the write order, which is what the inverse
            // walk needs.
            GestureLevel& level = m_gestureStack.back();
            for (Change& c : m_openTransaction->changes)
                level.tx.changes.push_back(std::move(c));
            ++level.transactions;
        } else {
            m_undoStack.push_back(std::move(*m_openTransaction));
            if (m_undoStack.size() > kMaxUndo)
                m_undoStack.erase(m_undoStack.begin());
            m_redoStack.clear();
        }
    }
    m_openTransaction.reset();
    notifyChanged();
}

void Document::beginGesture(const QString& name)
{
    assert(!m_openTransaction && "beginGesture with an open transaction");
    GestureLevel level;
    level.tx.name = name;
    m_gestureStack.push_back(std::move(level));
}

void Document::endGesture()
{
    if (m_gestureStack.empty())
        return;
    assert(!m_openTransaction && "endGesture with an open transaction — commit it first");
    GestureLevel level = std::move(m_gestureStack.back());
    m_gestureStack.pop_back();
    // A gesture that wrote nothing is not a step in the journal: the same rule a
    // transaction with no change follows, so an empty Ctrl+Z cannot appear.
    if (level.transactions == 0 || level.tx.changes.empty()) {
        notifyChanged();
        return;
    }
    if (!m_gestureStack.empty()) {
        GestureLevel& parent = m_gestureStack.back();
        for (Change& c : level.tx.changes)
            parent.tx.changes.push_back(std::move(c));
        parent.transactions += level.transactions;
        notifyChanged();
        return;
    }
    // Outermost: the coalesced entry becomes ONE journal step, named after the
    // gesture (that is the name the GUI's undo tooltip and the CLI print).
    level.tx.stateId = ++m_stateCounter;
    m_currentStateId = level.tx.stateId;
    m_undoStack.push_back(std::move(level.tx));
    if (m_undoStack.size() > kMaxUndo)
        m_undoStack.erase(m_undoStack.begin());
    m_redoStack.clear();
    notifyChanged();
}

void Document::abortGesture()
{
    if (m_gestureStack.empty())
        return;
    assert(!m_openTransaction && "abortGesture with an open transaction — roll it back first");
    // The whole action is dropped, in reverse write order — the same walk
    // rollbackTransaction does, over every command the gesture folded in.
    for (auto level = m_gestureStack.rbegin(); level != m_gestureStack.rend(); ++level)
        for (auto it = level->tx.changes.rbegin(); it != level->tx.changes.rend(); ++it)
            applyInverse(*it);
    m_gestureStack.clear();
    // The document is back to the state the last pushed step leads to (or to
    // as-built when the gesture was the first action).
    m_currentStateId = m_undoStack.empty() ? 0 : m_undoStack.back().stateId;
    notifyChanged();
}

void Document::rollbackTransaction()
{
    if (!m_openTransaction)
        return;
    // Walk back the recorded changes in reverse.
    for (auto it = m_openTransaction->changes.rbegin();
         it != m_openTransaction->changes.rend(); ++it)
        applyInverse(*it);
    m_openTransaction.reset();
    notifyChanged();
}

QString Document::undo()
{
    // A half-built gesture is not a past state: refuse, exactly as an open
    // transaction is refused (END GESTURE / ABORT GESTURE decide first).
    if (m_undoStack.empty() || m_openTransaction || !m_gestureStack.empty())
        return {};
    Transaction tx = std::move(m_undoStack.back());
    m_undoStack.pop_back();
    for (auto it = tx.changes.rbegin(); it != tx.changes.rend(); ++it)
        applyInverse(*it);
    const QString name = tx.name;
    m_redoStack.push_back(std::move(tx));
    m_currentStateId = m_undoStack.empty() ? 0 : m_undoStack.back().stateId;
    notifyChanged();
    return name;
}

QString Document::redo()
{
    if (m_redoStack.empty() || m_openTransaction || !m_gestureStack.empty())
        return {};
    Transaction tx = std::move(m_redoStack.back());
    m_redoStack.pop_back();
    for (const Change& change : tx.changes)
        applyForward(change);
    const QString name = tx.name;
    m_currentStateId = tx.stateId;
    m_undoStack.push_back(std::move(tx));
    notifyChanged();
    return name;
}

void Document::markLoaded()
{
    assert(!m_openTransaction && "markLoaded with an open transaction — a load must be committed first");
    assert(m_gestureStack.empty() && "markLoaded inside a gesture");
    // The journal of a file read is dropped whole: nothing in it is an action
    // the practitioner took, so nothing in it is a step a Ctrl+Z should take back.
    m_undoStack.clear();
    m_redoStack.clear();
    // stateId 0 is "as built/loaded" — the very definition the undo history and
    // the GUI's unsaved flag share. The state COUNTER is left alone: ids are
    // never reused, so a stale id can never alias a later state.
    m_currentStateId = 0;
    notifyChanged();
}

// The design model's slot name inside a Change::Design (one place, so the
// commands, the journal and the test spell it the same).
namespace {
constexpr const char* kPcbDesignKey = "pcb_design";
constexpr const char* kPcbComponentsKey = "pcb_components";
constexpr const char* kPcbBoardKey = "pcb_board";
} // namespace

void Document::setPcbDesign(const QJsonObject& d)
{
    if (d == m_pcbDesign)
        return; // an edit that changes nothing is not a step in the journal
    if (m_openTransaction) {
        Change c;
        c.kind = Change::Kind::Design;
        c.id = 0;
        c.metaKey = QString::fromLatin1(kPcbDesignKey);
        c.before = m_pcbDesign;
        c.after = d;
        m_openTransaction->changes.push_back(std::move(c));
    }
    m_pcbDesign = d;
}

// Same shape as setPcbDesign, for the component table. The reader and the
// .PcbDoc writer both need the ORIGIN to be the one the pads agree with.
void Document::setPcbComponents(const QJsonObject& c)
{
    if (c == m_pcbComponents)
        return;
    if (m_openTransaction) {
        Change change;
        change.kind = Change::Kind::Design;
        change.id = 0;
        change.metaKey = QString::fromLatin1(kPcbComponentsKey);
        change.before = m_pcbComponents;
        change.after = c;
        m_openTransaction->changes.push_back(std::move(change));
    }
    m_pcbComponents = c;
}

// LIB-8 — the board's own contour and stack. Same shape as the two design
// objects above: one blob, one Change::Design slot, so editing it (a future
// outline edit) is one UNDO and a save carries it.
void Document::setPcbBoard(const QJsonObject& b)
{
    if (b == m_pcbBoard)
        return;
    if (m_openTransaction) {
        Change change;
        change.kind = Change::Kind::Design;
        change.id = 0;
        change.metaKey = QString::fromLatin1(kPcbBoardKey);
        change.before = m_pcbBoard;
        change.after = b;
        m_openTransaction->changes.push_back(std::move(change));
    }
    m_pcbBoard = b;
}

void Document::applyInverse(const Change& change)
{
    switch (change.kind) {
    case Change::Kind::Added: {
        m_entities.erase(change.id);
        m_drawOrder.erase(std::remove(m_drawOrder.begin(), m_drawOrder.end(), change.id),
                          m_drawOrder.end());
        break;
    }
    case Change::Kind::Removed: {
        auto e = entityFromJson(change.before);
        if (e) {
            e->m_id = change.id;
            m_entities.emplace(change.id, std::move(e));
            // Back to its own slot, not to the end: the drawing must look the
            // same after an undo, and the digest measures exactly that.
            if (change.index >= 0 && change.index <= int(m_drawOrder.size()))
                m_drawOrder.insert(m_drawOrder.begin() + change.index, change.id);
            else
                m_drawOrder.push_back(change.id);
        }
        break;
    }
    case Change::Kind::Modified: {
        Entity* e = entity(change.id);
        if (e)
            e->fromJson(change.before);
        break;
    }
    case Change::Kind::Design: {
        // One document-level object, one slot: the whole blob goes back.
        if (change.metaKey == QLatin1String(kPcbDesignKey))
            m_pcbDesign = change.before;
        else if (change.metaKey == QLatin1String(kPcbComponentsKey))
            m_pcbComponents = change.before;
        else if (change.metaKey == QLatin1String(kPcbBoardKey))
            m_pcbBoard = change.before;
        break;
    }
    }
    // An undo is a change too (PCB-B2): a live index that only listened to the
    // forward path would show the board the user just undid.
    if (change.kind != Change::Kind::Design)
        noteEntityChanged(change.id);
}

void Document::applyForward(const Change& change)
{
    switch (change.kind) {
    case Change::Kind::Added: {
        auto e = entityFromJson(change.after);
        if (e) {
            e->m_id = change.id;
            m_entities.emplace(change.id, std::move(e));
            if (change.index >= 0 && change.index <= int(m_drawOrder.size()))
                m_drawOrder.insert(m_drawOrder.begin() + change.index, change.id);
            else
                m_drawOrder.push_back(change.id);
        }
        break;
    }
    case Change::Kind::Removed: {
        m_entities.erase(change.id);
        m_drawOrder.erase(std::remove(m_drawOrder.begin(), m_drawOrder.end(), change.id),
                          m_drawOrder.end());
        break;
    }
    case Change::Kind::Modified: {
        Entity* e = entity(change.id);
        if (e)
            e->fromJson(change.after);
        break;
    }
    case Change::Kind::Design: {
        if (change.metaKey == QLatin1String(kPcbDesignKey))
            m_pcbDesign = change.after;
        else if (change.metaKey == QLatin1String(kPcbComponentsKey))
            m_pcbComponents = change.after;
        else if (change.metaKey == QLatin1String(kPcbBoardKey))
            m_pcbBoard = change.after;
        break;
    }
    }
    if (change.kind != Change::Kind::Design)
        noteEntityChanged(change.id);
}

const Layer* Document::layer(LayerId id) const
{
    for (const Layer& l : m_layers)
        if (l.id == id)
            return &l;
    return nullptr;
}

Layer* Document::layerByName(const QString& name)
{
    for (Layer& l : m_layers)
        if (l.name.compare(name, Qt::CaseInsensitive) == 0)
            return &l;
    return nullptr;
}

const Layer* Document::layerByName(const QString& name) const
{
    for (const Layer& l : m_layers)
        if (l.name.compare(name, Qt::CaseInsensitive) == 0)
            return &l;
    return nullptr;
}

bool Document::hasPcbTags() const
{
    for (const EntityId id : m_drawOrder) {
        const auto it = m_entities.find(id);
        if (it != m_entities.end() &&
            it->second->extra().contains(QStringLiteral("pcb.role")))
            return true;
    }
    return false;
}

LayerId Document::ensureLayer(const QString& name, uint32_t rgb, bool visible, bool locked)
{
    if (Layer* existing = layerByName(name))
        return existing->id;
    Layer l;
    l.id = m_nextLayerId++;
    l.name = name;
    l.rgb = rgb;
    l.visible = visible;
    l.locked = locked;
    m_layers.push_back(l);
    notifyChanged();
    return l.id;
}

void Document::setLayerProps(LayerId id, uint32_t rgb, bool visible, bool locked)
{
    for (Layer& l : m_layers) {
        if (l.id == id) {
            l.rgb = rgb;
            l.visible = visible;
            l.locked = locked;
            notifyChanged();
            return;
        }
    }
}

void Document::setLayerPrintable(LayerId id, bool printable)
{
    for (Layer& l : m_layers)
        if (l.id == id)
            l.printable = printable;
}

void Document::setLayerAlpha(LayerId id, int alphaPct)
{
    for (Layer& l : m_layers) {
        if (l.id == id) {
            l.alpha = std::clamp(alphaPct, 0, 100);
            notifyChanged();
            return;
        }
    }
}

void Document::setLayerRank(LayerId id, int rank)
{
    for (Layer& l : m_layers) {
        if (l.id == id) {
            l.rank = rank;
            notifyChanged();
            return;
        }
    }
}

void Document::setLayerGerberRole(LayerId id, const QString& role)
{
    for (Layer& l : m_layers) {
        if (l.id == id) {
            l.gerberRole = role;
            notifyChanged();
            return;
        }
    }
}

void Document::setLayerCamMeta(LayerId id, const QJsonObject& meta)
{
    for (Layer& l : m_layers) {
        if (l.id == id) {
            l.camMeta = meta;
            notifyChanged();
            return;
        }
    }
}

std::vector<const Layer*> Document::layersByPaintOrder() const
{
    std::vector<const Layer*> out;
    out.reserve(m_layers.size());
    for (const Layer& l : m_layers)
        out.push_back(&l);
    std::stable_sort(out.begin(), out.end(),
                     [](const Layer* a, const Layer* b) { return a->rank < b->rank; });
    return out;
}

bool Document::moveLayerPaintOrder(LayerId id, int delta)
{
    if (delta == 0 || !layer(id))
        return false;
    std::vector<const Layer*> order = layersByPaintOrder();
    int index = -1;
    for (size_t i = 0; i < order.size(); ++i)
        if (order[i]->id == id)
            index = int(i);
    const int target = index + (delta > 0 ? 1 : -1);
    if (index < 0 || target < 0 || target >= int(order.size()))
        return false; // already at the bottom/top of the stack
    std::swap(order[size_t(index)], order[size_t(target)]);
    // Materialize the new order as ranks 0..n-1 (an explicit stack from now
    // on; before the first move all-zero ranks keep pure draw order).
    for (size_t i = 0; i < order.size(); ++i)
        const_cast<Layer*>(order[i])->rank = int(i);
    notifyChanged();
    return true;
}

bool Document::removeLayer(LayerId id)
{
    if (id == 0 || id == m_currentLayer)
        return false;
    for (const auto& [eid, e] : m_entities)
        if (e->layerId() == id)
            return false;
    m_layers.erase(std::remove_if(m_layers.begin(), m_layers.end(),
                                  [id](const Layer& l) { return l.id == id; }),
                   m_layers.end());
    notifyChanged();
    return true;
}

bool Document::dropEmptyLayerZero()
{
    if (m_currentLayer == 0)
        return false;
    const auto it = std::find_if(m_layers.begin(), m_layers.end(),
                                 [](const Layer& l) { return l.id == 0; });
    if (it == m_layers.end())
        return false;
    // Any reference — a document entity OR a block-definition entity —
    // keeps the layer (undo can resurrect document entities on it too, but
    // the two call sites run on a virgin document / a fresh load where the
    // undo stack holds nothing older than the check below).
    for (const auto& [eid, e] : m_entities)
        if (e->layerId() == 0)
            return false;
    for (const auto& blk : m_blocks)
        for (const auto& e : blk->entities)
            if (e->layerId() == 0)
                return false;
    m_layers.erase(it);
    notifyChanged();
    return true;
}

BBox2d Document::entityBounds(const Entity& e) const
{
    const auto* ins = dynamic_cast<const InsertEntity*>(&e);
    if (!ins)
        return e.bounds();
    const BlockDef* def = blockByName(ins->blockName);
    if (!def)
        return e.bounds();
    const Xform2d xf = ins->insertXform(def->basePoint);
    BBox2d box;
    for (const auto& sub : def->entities) {
        auto ghost = sub->clone();
        ghost->transform(xf);
        box.expand(ghost->bounds());
    }
    return box.isValid() ? box : e.bounds();
}

const BlockDef* Document::blockByName(const QString& name) const
{
    for (const auto& b : m_blocks)
        if (b->name.compare(name, Qt::CaseInsensitive) == 0)
            return b.get();
    return nullptr;
}

BlockDef* Document::blockByName(const QString& name)
{
    for (auto& b : m_blocks)
        if (b->name.compare(name, Qt::CaseInsensitive) == 0)
            return b.get();
    return nullptr;
}

const BlockDef* Document::blockById(int64_t id) const
{
    for (const auto& b : m_blocks)
        if (b->id == id)
            return b.get();
    return nullptr;
}

BlockDef* Document::createBlock(const QString& name, const Vec2d& basePoint)
{
    if (BlockDef* existing = blockByName(name))
        return existing;
    auto def = std::make_unique<BlockDef>();
    def->id = m_nextBlockId++;
    def->name = name;
    def->basePoint = basePoint;
    m_blocks.push_back(std::move(def));
    notifyChanged();
    return m_blocks.back().get();
}

Layout* Document::layoutByName(const QString& name)
{
    for (Layout& l : m_layouts)
        if (l.name.compare(name, Qt::CaseInsensitive) == 0)
            return &l;
    return nullptr;
}

Layout* Document::ensureLayout(const QString& name)
{
    if (Layout* existing = layoutByName(name))
        return existing;
    Layout l;
    l.id = m_nextLayoutId++;
    l.name = name;
    m_layouts.push_back(l);
    notifyChanged();
    return &m_layouts.back();
}

const DimStyle& Document::dimStyle(const QString& name) const
{
    for (const DimStyle& s : m_dimStyles)
        if (s.name.compare(name, Qt::CaseInsensitive) == 0)
            return s;
    return m_dimStyles.front();
}

DimStyle& Document::currentDimStyle()
{
    return m_dimStyles.front(); // "Standard" is always index 0 in v1
}

void Document::upsertDimStyle(const DimStyle& style)
{
    for (DimStyle& s : m_dimStyles) {
        if (s.name.compare(style.name, Qt::CaseInsensitive) == 0) {
            s = style;
            notifyChanged();
            return;
        }
    }
    m_dimStyles.push_back(style);
    notifyChanged();
}

uint32_t Document::resolveColor(const Entity& e) const
{
    if (!e.color().byLayer)
        return e.color().rgb;
    const Layer* l = layer(e.layerId());
    return l ? l->rgb : 0xFFFFFF;
}

void Document::restoreLayer(const Layer& l)
{
    for (Layer& existing : m_layers) {
        if (existing.id == l.id) {
            existing = l;
            return;
        }
    }
    m_layers.push_back(l);
    m_nextLayerId = std::max(m_nextLayerId, l.id + 1);
}

void Document::restoreEntity(std::unique_ptr<Entity> entity, EntityId id)
{
    entity->m_id = id;
    m_entities.emplace(id, std::move(entity));
    m_drawOrder.push_back(id);
    noteEntityChanged(id); // a load is a change too: revision() starts here
    m_nextId = std::max(m_nextId, id + 1);
}

// ------------------------------------------------------- change journal
void Document::noteEntityChanged(EntityId id)
{
    ++m_revision;
    m_revisionLog.push_back(RevisionEntry{m_revision, id});
    if (m_revisionLog.size() > kMaxRevisionLog)
        m_revisionLog.erase(m_revisionLog.begin(),
                            m_revisionLog.begin() +
                                std::ptrdiff_t(m_revisionLog.size() - kMaxRevisionLog));
}

bool Document::entityChangesSince(uint64_t since, std::vector<EntityId>& out) const
{
    out.clear();
    if (since > m_revision)
        return false; // a revision from the future: not ours to interpret
    if (since == m_revision)
        return true; // nothing happened
    // The log must reach back to `since + 1`; otherwise the delta is
    // incomplete and the caller has to rescan. Never a partial answer.
    if (m_revisionLog.empty() || m_revisionLog.front().rev > since + 1)
        return false;
    // Walk back from the end (the common case is a handful of entries).
    for (auto it = m_revisionLog.rbegin(); it != m_revisionLog.rend(); ++it) {
        if (it->rev <= since)
            break;
        out.push_back(it->id);
    }
    return true;
}

const SketchInfo* Document::sketchById(int64_t id) const
{
    for (const SketchInfo& s : m_sketches)
        if (s.id == id)
            return &s;
    return nullptr;
}

const SketchInfo* Document::sketchByName(const QString& name) const
{
    for (const SketchInfo& s : m_sketches)
        if (s.name.compare(name, Qt::CaseInsensitive) == 0)
            return &s;
    return nullptr;
}

int64_t Document::createSketch(const QString& name, const WorkPlane& plane)
{
    if (sketchByName(name))
        return 0; // names are unique (0 = refused, ids start at 1)
    SketchInfo info;
    info.id = m_nextSketchId++;
    info.name = name;
    info.plane = plane;
    m_sketches.push_back(info);
    notifyChanged();
    return info.id;
}

bool Document::renameSketch(int64_t id, const QString& name)
{
    if (name.trimmed().isEmpty())
        return false;
    const SketchInfo* clash = sketchByName(name);
    if (clash && clash->id != id)
        return false;
    for (SketchInfo& s : m_sketches) {
        if (s.id == id) {
            s.name = name.trimmed();
            notifyChanged();
            return true;
        }
    }
    return false;
}

bool Document::removeSketch(int64_t id)
{
    const auto it = std::find_if(m_sketches.begin(), m_sketches.end(),
                                 [id](const SketchInfo& s) { return s.id == id; });
    if (it == m_sketches.end())
        return false;
    m_sketches.erase(it);
    // Keep the entities, drop their tags ("delete = registry entry + untag").
    for (auto mit = m_sketchMembership.begin(); mit != m_sketchMembership.end();)
        mit = (mit->second == id) ? m_sketchMembership.erase(mit) : std::next(mit);
    if (m_activeSketch == id)
        m_activeSketch = 0;
    notifyChanged();
    return true;
}

void Document::setActiveSketch(int64_t id)
{
    if (m_activeSketch == id)
        return;
    m_activeSketch = id;
    notifyChanged();
}

int64_t Document::entitySketch(EntityId id) const
{
    const auto it = m_sketchMembership.find(id);
    return it == m_sketchMembership.end() ? 0 : it->second;
}

void Document::setEntitySketch(EntityId id, int64_t sketchId)
{
    if (sketchId == 0)
        m_sketchMembership.erase(id);
    else
        m_sketchMembership[id] = sketchId;
}

std::vector<EntityId> Document::sketchEntities(int64_t sketchId) const
{
    std::vector<EntityId> ids;
    for (const EntityId id : m_drawOrder)
        if (entitySketch(id) == sketchId)
            ids.push_back(id);
    return ids;
}

void Document::restoreSketch(const SketchInfo& info)
{
    m_sketches.push_back(info);
    m_nextSketchId = std::max(m_nextSketchId, info.id + 1);
}

void Document::notifyChanged()
{
    for (const auto& fn : m_listeners)
        fn();
}

} // namespace viki
