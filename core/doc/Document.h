#pragma once

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include <QJsonObject>
#include <QString>

#include "Block.h"
#include "DimStyle.h"
#include "Layout.h"
#include "Entity.h"
#include "Layer.h"
#include "ParamTable.h"
#include "SheetInfo.h"
#include "solid/WorkPlane.h"

namespace viki {

enum class DisplayUnits { Millimeters, Inches };

// One recorded mutation inside a transaction. Inverses are replayed on undo.
struct Change {
    // Design = a whole-document OBJECT that is not an entity: today the PCB
    // design model (`pcb_design`: net classes, rule sets, clearance matrix).
    // It is carried as the before/after JSON blob rather than diffed, because
    // the model is one document-level value that commands replace whole — and
    // "one undo restores the document" has to hold for a rule edit too, not
    // only for geometry. `id` and `index` are unused for this kind.
    enum class Kind { Added, Removed, Modified, Design };
    Kind kind;
    EntityId id;
    QJsonObject before; // Removed / Modified
    QJsonObject after;  // Added / Modified
    QString metaKey;    // Design: which document object (kPcbDesignKey)
    // Draw-order slot the entity occupied (Added / Removed). The journal restores
    // it, so undo puts a deleted entity back WHERE IT WAS instead of at the end:
    // "one undo restores the document" has to mean the same drawing, not the same
    // set of entities in another order (measured on the document digest).
    int index = -1;
};

struct Transaction {
    QString name;
    std::vector<Change> changes;
    // Unique for the document's lifetime, assigned at commit — the identity
    // of the state this transaction leads TO (see Document::stateId()).
    uint64_t stateId = 0;
};

// A sketch is a LIGHTWEIGHT reference: a name + a work plane + the 2D
// entities drawn while it was active (tracked by membership tags, not by
// ownership). Solids built from a sketch keep NO dependency back to it —
// editing a sketch never regenerates a generated solid.
struct SketchInfo {
    int64_t id = 0;
    QString name;
    WorkPlane plane;
};

// The drawing database. ALL mutations go through addEntity / removeEntity /
// beginModify+endModify so the undo journal and change notifications are
// recorded at a single choke point — commands never write undo logic.
class Document {
public:
    Document();

    // --- entity access
    Entity* entity(EntityId id);
    const Entity* entity(EntityId id) const;
    // Draw order (insertion order). Iterate this for rendering and queries.
    const std::vector<EntityId>& drawOrder() const { return m_drawOrder; }
    size_t entityCount() const { return m_entities.size(); }
    BBox2d extents() const;
    // Insert-aware bounds (block references expand their definition).
    BBox2d entityBounds(const Entity& e) const;

    // --- mutations (require an open transaction)
    EntityId addEntity(std::unique_ptr<Entity> entity);
    bool removeEntity(EntityId id);
    // Capture-before / capture-after pair around any in-place edit.
    Entity* beginModify(EntityId id);
    void endModify(EntityId id);

    // --- transactions / undo
    void beginTransaction(const QString& name);
    void commitTransaction();
    void rollbackTransaction();
    bool inTransaction() const { return m_openTransaction != nullptr; }

    // --- GESTURES: several transactions, ONE undo (PCB-B1)
    //
    // A transaction is the unit of ONE COMMAND. A gesture is the unit of one
    // USER ACTION, which may take several commands: paste then place, route then
    // gloss, a macro that runs a script of edits. Between beginGesture(name) and
    // endGesture() every transaction committed in between is COALESCED into a
    // single journal entry, so one Ctrl+Z takes the whole action back — whatever
    // the number of commands, entities and document objects it touched.
    //
    // The API is deliberately on Document and not on the command layer: commands
    // stay unaware of grouping (they open one transaction each, as always), and
    // the journal is the single place that decides how many steps exist.
    //
    //  * nesting is allowed: an inner gesture hands its changes to the enclosing
    //    one, and only the outermost end pushes a step;
    //  * a gesture that wrote nothing is NOT a step (the same rule a transaction
    //    that changed nothing follows — an empty Ctrl+Z is a bug, not a feature);
    //  * endGesture() while a transaction is open is a programming error: the
    //    transaction must be committed or rolled back first (asserted);
    //  * undo()/redo() REFUSE while a gesture is open, exactly as they refuse
    //    while a transaction is open: a half-built gesture is not a past state;
    //  * abortGesture() applies the inverses of everything the gesture wrote, in
    //    reverse — the whole action is dropped, not committed in pieces.
    void beginGesture(const QString& name);
    void endGesture();
    void abortGesture();
    bool inGesture() const { return !m_gestureStack.empty(); }
    int gestureDepth() const { return int(m_gestureStack.size()); }
    // Commands coalesced into the open (innermost) gesture so far.
    int gestureTransactionCount() const
    {
        return m_gestureStack.empty() ? 0 : m_gestureStack.back().transactions;
    }
    // Journal depth: how many Ctrl+Z separate the current state from the state
    // the document had as built/loaded. What the PCB-B1 table is measured with.
    int undoDepth() const { return int(m_undoStack.size()); }
    int redoDepth() const { return int(m_redoStack.size()); }

    // READING A FILE IS NOT AN EDIT — the ONE call that says so.
    //
    // A loader that builds a document inside a transaction (`.PcbDoc`,
    // `.SchDoc`, a Gerber kit) leaves that transaction in the journal, so the
    // practitioner's first Ctrl+Z after File>Open would undo the IMPORT and
    // blank the drawing — measured on `S5M0PCBA1` (card t_f8ea33cf): `open
    // board.PcbDoc --exec UNDO` printed "undid Import PcbDoc" and the board was
    // gone. The unsaved flag and the journal are two different things, and a
    // document that has just been read from disk is neither dirty nor undoable.
    //
    // markLoaded() is therefore called at ADOPTION — the moment a freshly read
    // document becomes the session document (openFileAny(), the GUI's
    // adoptDocument()) — and NEVER by an importer: importing INTO an existing
    // document stays one undoable step (tests/test_gerberkit.cpp and
    // tests/test_excellon.cpp pin that, and it is the right contract for
    // File>Import).
    //
    // What it does NOT touch: the entities, the state counter (state ids are
    // never reused, see stateId()) and the change journal behind
    // entityChangesSince() — only the undo/redo history is dropped, and the
    // document becomes "as loaded" (stateId 0).
    void markLoaded();

    bool canUndo() const { return !m_undoStack.empty() && !inGesture(); }
    bool canRedo() const { return !m_redoStack.empty() && !inGesture(); }
    // Return the name of the undone/redone transaction, empty if none.
    QString undo();
    QString redo();
    // Identity of the CURRENT state in undo history: 0 = as built/loaded,
    // else the id of the last applied transaction. Ids are never reused
    // (an abandoned redo branch, or eviction by the capped undo stack,
    // retires them forever), so "same state as the one last saved" is a
    // plain id comparison — that is the GUI's unsaved-changes flag.
    //
    // Tracked explicitly rather than read off the undo stack: during a GESTURE the
    // document changes while no step has been pushed yet, and a dirty flag that
    // said "nothing to save" in the middle of a paste-then-place would be a lie.
    uint64_t stateId() const { return m_currentStateId; }

    // --- change journal (PCB-B2 / M10)
    //
    // stateId() answers "is this the same STATE?", which is what the undo
    // history and the unsaved flag need. A live index needs a different
    // question: "WHICH entities moved since I last looked?" Without an answer
    // every query has to rescan the whole document, and a panel that asks on
    // every mouse-move pays for the whole board.
    //
    // So the document keeps a small, capped log of the entity ids it touched,
    // each stamped with a monotonically increasing `revision`. It is a CACHE of
    // the journal's own traffic, not a second source of truth: the ids are
    // appended at the same three funnels that mutating already goes through
    // (addEntity, removeEntity, endModify) and on every undo/redo replay
    // (applyInverse/applyForward), so nothing can change an entity behind it.
    //
    // `entityChangesSince(revision, out)` is honest about its limits: when the
    // asked revision has fallen out of the capped log it returns FALSE and the
    // caller must rescan — a stale answer is never returned as a delta.
    uint64_t revision() const { return m_revision; }
    bool entityChangesSince(uint64_t since, std::vector<EntityId>& out) const;


    // --- layers
    const std::vector<Layer>& layers() const { return m_layers; }
    const Layer* layer(LayerId id) const;
    Layer* layerByName(const QString& name);
    // Read-only twin: a report that asks "does this board carry MID3" must not
    // need a mutable document (the pad stack command asks exactly that).
    const Layer* layerByName(const QString& name) const;
    // Direct (non-journaled) layer creation/update — import, load, manager.
    LayerId ensureLayer(const QString& name, uint32_t rgb = 0xFFFFFF,
                        bool visible = true, bool locked = false);
    void setLayerProps(LayerId id, uint32_t rgb, bool visible, bool locked);
    void setLayerPrintable(LayerId id, bool printable);
    // Compositing opacity, clamped to 0..100 (100 = opaque, the default).
    void setLayerAlpha(LayerId id, int alphaPct);
    // Paint rank: LOWER paints first. Ties keep document draw order, so a
    // document where every layer has rank 0 renders exactly as before.
    void setLayerRank(LayerId id, int rank);
    // CAM role metadata token (see doc/GerberRole.h); empty clears it.
    void setLayerGerberRole(LayerId id, const QString& role);
    // CAM source tables (aperture/tool JSON — see Layer.camMeta). Direct
    // edit like every other layer property; {} clears.
    void setLayerCamMeta(LayerId id, const QJsonObject& meta);
    // Layers stable-sorted by rank (ties keep table order) — the render stack.
    std::vector<const Layer*> layersByPaintOrder() const;
    // Move a layer one slot up (+1 = painted later / on top) or down (-1)
    // in the paint order; materializes ranks 0..n-1. False at the ends.
    bool moveLayerPaintOrder(LayerId id, int delta);
    // Deletes an empty, non-current layer. False if it has entities/is current/is 0.
    bool removeLayer(LayerId id);
    // Drops the DEFAULT layer "0" (id 0) when it is pure constructor residue:
    // not current, no document entity and no block entity references it.
    // Used after a fab-kit import into a virgin document (the kit brings its
    // own named layers) and by the load path when the file has no id-0 row.
    // Ordinary flows (DXF, 2D drawing) keep layer "0" untouched.
    bool dropEmptyLayerZero();
    LayerId currentLayer() const { return m_currentLayer; }
    void setCurrentLayer(LayerId id) { m_currentLayer = id; }
    uint32_t resolveColor(const Entity& e) const;

    // --- blocks (definition edits are direct/not journaled — v1 choice)
    const std::vector<std::unique_ptr<BlockDef>>& blocks() const { return m_blocks; }
    const BlockDef* blockByName(const QString& name) const;
    BlockDef* blockByName(const QString& name);
    const BlockDef* blockById(int64_t id) const;
    // Creates (or returns) a definition; entities are moved in directly.
    BlockDef* createBlock(const QString& name, const Vec2d& basePoint);

    // --- layouts (paper space; direct edits — v1 choice)
    const std::vector<Layout>& layouts() const { return m_layouts; }
    Layout* layoutByName(const QString& name);
    Layout* ensureLayout(const QString& name);

    // --- dimension styles (direct edits, not journaled — v1 choice)
    const DimStyle& dimStyle(const QString& name) const;
    DimStyle& currentDimStyle();
    const std::vector<DimStyle>& dimStyles() const { return m_dimStyles; }
    void upsertDimStyle(const DimStyle& style);

    // --- sketches (first-class lightweight references; direct edits like
    // layers/blocks — not journaled, v1 choice). While a sketch is OPEN
    // (activeSketch() != 0) every entity added through addEntity is tagged as
    // belonging to it. Deleting a sketch keeps the entities and drops the tag.
    const std::vector<SketchInfo>& sketches() const { return m_sketches; }
    const SketchInfo* sketchById(int64_t id) const;
    const SketchInfo* sketchByName(const QString& name) const;
    int64_t createSketch(const QString& name, const WorkPlane& plane);
    bool renameSketch(int64_t id, const QString& name);
    bool removeSketch(int64_t id); // drops registry entry + tags, keeps entities
    int64_t activeSketch() const { return m_activeSketch; }
    void setActiveSketch(int64_t id); // 0 = none
    // Sketch membership of one entity (0 = untagged).
    int64_t entitySketch(EntityId id) const;
    void setEntitySketch(EntityId id, int64_t sketchId); // 0 clears the tag
    // Entities tagged with this sketch, in draw order.
    std::vector<EntityId> sketchEntities(int64_t sketchId) const;
    // Load path: restore a registry entry / a membership tag with stored ids.
    void restoreSketch(const SketchInfo& info);

    // --- user parameters (named values with expressions; d=10, w=2*d).
    // Direct edits (not journaled — v1 choice, like dim styles / layers).
    // Persisted in .vkd. Groundwork for driving dimensions/features later.
    const ParamTable& params() const { return m_params; }
    ParamTable& params() { return m_params; }

    // --- settings
    DisplayUnits displayUnits() const { return m_displayUnits; }
    void setDisplayUnits(DisplayUnits u) { m_displayUnits = u; }
    QString filePath() const { return m_filePath; }
    void setFilePath(const QString& p) { m_filePath = p; }

    // --- PCB design model (net classes + design rules), one document-level
    // object. Written by the .PcbDoc importer, persisted in the .vkd as the
    // "pcb_design" meta object, read back by PCBRULES / PCBDRC. Empty for a
    // document that is not a board.
    //
    // JOURNALED SINCE E4: inside an open transaction the write is recorded as
    // one Change::Design, so editing a rule value / a set priority / a class
    // membership is undone by a single UNDO — the reason an edit through the
    // Board Setup panel is worth anything. Outside a transaction (importer,
    // file load) the write stays direct, exactly as before: those paths build
    // the document, they do not edit it.
    // --- IMPORT PROVENANCE: what the reader that built this document mapped,
    // what it left out (name + population) and which container it read.
    // Published by `query --describe` as `unknownObjects` and `import`, so
    // "this plan lost 19 HATCH" stays answerable after a save and a reload
    // instead of living only in the import's messages. Provenance is not an
    // edit: the write is direct and never enters the journal.
    const QJsonObject& importReport() const { return m_importReport; }
    void setImportReport(const QJsonObject& r) { m_importReport = r; }
    bool hasImportReport() const { return !m_importReport.isEmpty(); }

    const QJsonObject& pcbDesign() const { return m_pcbDesign; }
    void setPcbDesign(const QJsonObject& d);
    bool hasPcbDesign() const { return !m_pcbDesign.isEmpty(); }

    // --- PCB component table (E2): the .PcbDoc's Components6 records —
    // designator, footprint (PATTERN), layer, origin, rotation. The entity tags
    // carry `pcb.comp` but never the FOOTPRINT, and "which footprint is this
    // component" is not inferable from pad geometry: without this table the
    // inspector could only say "unknown". Written by the .PcbDoc importer,
    // persisted in the .vkd as the "pcb_components" meta object, read back by
    // PCBINSPECT / the Properties dock. Not journaled (v1 choice, like the
    // design model).
    // True when any entity carries a `pcb.*` tag: this document is a BOARD, so
    // "top of the layer stack" is a physical fact about it. A schematic also has
    // ranked layers (wires above symbols) but no stack: picking there stays
    // nearest-first (render/HitTest.h).
    bool hasPcbTags() const;

    // --- the file this board was imported FROM (the .PcbDoc path). A board is
    // read out of an Altium container and the editor's way back out
    // (EXPORTPCBDOC) rewrites that container; without this the document knows
    // what it looks like but not what it came from. Persisted in the .vkd as
    // "pcb_source"; never part of the digest (it is provenance, not geometry),
    // and never the save target — a .vkd saved next to a board must not make
    // "save" overwrite the board.
    const QString& pcbSource() const { return m_pcbSource; }
    void setPcbSource(const QString& path) { m_pcbSource = path; }
    bool hasPcbSource() const { return !m_pcbSource.isEmpty(); }

    // Components6: designator -> footprint/layer/origin. JOURNALED when a
    // transaction is open (Change::Kind::Design, slot "pcb_components"), because
    // moving a part must move its ORIGIN with its pads: an undo that put the pads
    // back while leaving the origin moved would leave the board self-
    // contradictory, and the .PcbDoc writer reads this table.
    const QJsonObject& pcbComponents() const { return m_pcbComponents; }
    void setPcbComponents(const QJsonObject& c);
    bool hasPcbComponents() const { return !m_pcbComponents.isEmpty(); }

    // --- THE BOARD ITSELF (card LIB-8): the contour a 3D body is extruded
    // from, and the layer stack that gives it a thickness. Read from the
    // .PcbDoc's `Board6` stream (io/altium/Board6Io.h) and persisted in the .vkd
    // as the "pcb_board" meta object:
    //
    //   {"version":1,
    //    "outline":{"source":"Board6","layer":"TOP","vertices":[[x,y],...],
    //               "area":4500.0,"bbox":[x0,y0,x1,y1],"segments":12,"arcs":0},
    //    "stack":{"source":"V9_STACK","thickness":0.41148,
    //             "layers":[{"name":"Top Layer","kind":"copper","height":0.03556,
    //                        "material":""}, ...]}}
    //
    // The vertices are the ring as it will be extruded (mm, closed, the first
    // point not repeated). A board imported before this key existed simply has
    // none, and PCB3D says so by name instead of inventing a substrate.
    // Journaled like the component table (Change::Kind::Design, slot
    // "pcb_board") — it is design data, not provenance.
    const QJsonObject& pcbBoard() const { return m_pcbBoard; }
    void setPcbBoard(const QJsonObject& b);
    bool hasPcbBoard() const { return !m_pcbBoard.isEmpty(); }

    // --- the sheet's TITLE BLOCK (S3.4): title, revision, date, author, sheet
    // n/N and the page size. The field values are the truth; sch/TitleBlock
    // projects them into frame and box entities. Persisted in the .vkd as the
    // "sheet_info" meta object. Not journaled (v1 choice, like layers).
    const SheetInfo& sheetInfo() const { return m_sheetInfo; }
    void setSheetInfo(const SheetInfo& s) { m_sheetInfo = s; }
    bool hasSheetInfo() const { return !m_sheetInfo.isEmpty(); }

    // --- SAVED QUERIES (M4): {"version":1,"queries":{"name":"expression"}}.
    // The ONE piece of filter state that belongs to the document rather than to
    // the session: a named filter a colleague can replay. Persisted in the .vkd
    // as the "query_saved" meta object; direct edit, not journaled (the same v1
    // choice as layers and the design model).
    const QJsonObject& savedQueries() const { return m_savedQueries; }
    void setSavedQueries(const QJsonObject& q) { m_savedQueries = q; }
    bool hasSavedQueries() const { return !m_savedQueries.isEmpty(); }

    // --- THE DOCUMENT'S DECLARED KIND (new typed documents)
    // One of the CANONICAL mode keys defined by pcb/CrossSelect.h:
    // "drawing" | "schematic" | "pcb". Empty means UNDECLARED: the side is then
    // inferred from the `sch.*` / `pcb.*` entity tags, as every imported
    // document has always been. `pcb::sideOf()` is the ONLY reader of this
    // field, so the chip, the title, `query ui.mode.doc` and the two headless
    // twins cannot disagree about what a new document IS. Persisted in the
    // .vkd as the "doc_kind" meta object; direct edit, not journaled (the same
    // v1 choice as layers and the sheet info).
    const QString& docKind() const { return m_docKind; }
    void setDocKind(const QString& kind) { m_docKind = kind; }
    bool hasDocKind() const { return !m_docKind.isEmpty(); }

    // --- extra snap points (transient reference targets, e.g. the sketch-on-
    // face outline). Not journaled, not persisted; SnapEngine also considers
    // them so the profile can snap to real face features. Cleared when the
    // sketch reference is dropped.
    const std::vector<SnapPoint>& extraSnapPoints() const { return m_extraSnapPoints; }
    void setExtraSnapPoints(std::vector<SnapPoint> pts) { m_extraSnapPoints = std::move(pts); }
    void clearExtraSnapPoints() { m_extraSnapPoints.clear(); }

    // Change notification (any entity/undo mutation). GUI repaints on this.
    void addChangeListener(std::function<void()> fn) { m_listeners.push_back(std::move(fn)); }

    // Used by NativeStore on load: insert with a known id, no transaction.
    void restoreEntity(std::unique_ptr<Entity> entity, EntityId id);
    // Load path: restore a layer with its stored id (id 0 updates layer "0").
    void restoreLayer(const Layer& l);
    void setNextId(EntityId next) { m_nextId = next; }
    EntityId nextId() const { return m_nextId; }

private:
    void applyInverse(const Change& change);
    void applyForward(const Change& change);
    void notifyChanged();
    // The change journal's one writer (see revision()). Called by every funnel
    // that creates, removes or rewrites an entity.
    void noteEntityChanged(EntityId id);

    // Capped ring of (revision, entity) pairs. 8192 is far more than one gesture
    // can touch (a whole-board paste on S5M0PCBA1 is ~1 500) and small enough to
    // cost nothing to keep.
    struct RevisionEntry {
        uint64_t rev = 0;
        EntityId id = kInvalidEntityId;
    };
    static constexpr size_t kMaxRevisionLog = 8192;
    uint64_t m_revision = 0;
    std::vector<RevisionEntry> m_revisionLog; // ascending rev, oldest first

    std::unordered_map<EntityId, std::unique_ptr<Entity>> m_entities;
    std::vector<EntityId> m_drawOrder;
    EntityId m_nextId = 1;
    std::vector<SnapPoint> m_extraSnapPoints; // transient reference snap targets

    std::unique_ptr<Transaction> m_openTransaction;
    uint64_t m_stateCounter = 0; // last assigned Transaction::stateId
    // The state the document is IN (see stateId()): 0 = as built/loaded, else the
    // id of the last applied transaction. Kept apart from m_undoStack.top() so a
    // gesture in progress still reads as "modified".
    uint64_t m_currentStateId = 0;
    QJsonObject m_modifyBefore;
    std::vector<Transaction> m_undoStack;
    std::vector<Transaction> m_redoStack;
    static constexpr size_t kMaxUndo = 100;

    // One open gesture: the coalesced journal entry being built, and how many
    // commands' transactions have been folded into it (the report says it).
    struct GestureLevel {
        Transaction tx;
        int transactions = 0;
    };
    std::vector<GestureLevel> m_gestureStack;

    std::vector<SketchInfo> m_sketches;
    int64_t m_nextSketchId = 1;
    int64_t m_activeSketch = 0; // 0 = no sketch open
    // EntityId -> sketch id. Entries survive entity removal on purpose: undo
    // restores an entity under its original id, so its tag comes back too.
    std::unordered_map<EntityId, int64_t> m_sketchMembership;

    std::vector<Layer> m_layers;
    std::vector<std::unique_ptr<BlockDef>> m_blocks;
    int64_t m_nextBlockId = 1;
    std::vector<Layout> m_layouts;
    int64_t m_nextLayoutId = 1;
    std::vector<DimStyle> m_dimStyles{DimStyle{}};
    ParamTable m_params;
    QJsonObject m_pcbDesign; // net classes + design rules of an imported board
    QJsonObject m_pcbComponents; // Components6: designator -> footprint/layer/origin
    QJsonObject m_importReport;  // importer provenance (see importReport())
    QJsonObject m_pcbBoard;      // Board6: the outline ring + the layer stack (LIB-8)
    QString m_pcbSource; // the .PcbDoc this board was imported from (EXPORTPCBDOC's default)
    SheetInfo m_sheetInfo;   // title block fields of a schematic sheet (S3.4)
    QJsonObject m_savedQueries; // named filters carried by the .vkd (M4)
    QString m_docKind;           // declared kind: "drawing" | "schematic" | "pcb"
    LayerId m_currentLayer = 0;
    LayerId m_nextLayerId = 1;
    DisplayUnits m_displayUnits = DisplayUnits::Millimeters;
    QString m_filePath;
    std::vector<std::function<void()>> m_listeners;
};

// RAII transaction guard. Begins the transaction on construction; if commit()
// is not reached (early return, OCCT / serialization exception), the
// destructor rolls the transaction back. A leaked OPEN transaction silently
// disables undo forever (Document::undo refuses while one is open) — every
// begin/commit window with a throwing or early-returning body must use this.
class TransactionScope {
public:
    TransactionScope(Document& doc, const QString& name) : m_doc(doc)
    {
        m_doc.beginTransaction(name);
    }
    ~TransactionScope()
    {
        if (!m_closed)
            m_doc.rollbackTransaction();
    }
    TransactionScope(const TransactionScope&) = delete;
    TransactionScope& operator=(const TransactionScope&) = delete;

    void commit()
    {
        m_doc.commitTransaction();
        m_closed = true;
    }
    void rollback()
    {
        m_doc.rollbackTransaction();
        m_closed = true;
    }

private:
    Document& m_doc;
    bool m_closed = false;
};

} // namespace viki
