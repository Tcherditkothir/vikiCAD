#include "CommandProcessor.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include "io/FileOpen.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/Connectivity.h"
#include "pcb/CrossSelect.h"
#include "pcb/RuleSets.h"
#include "query/Query.h"
#include "sch/Netlist.h"

// M3 — cross-select between a schematic sheet and a board, and the placement it
// drives (R1, docs/manques-altium-vs-kicad9-2026-11-29.md, item M3).
//
// WHAT THIS IS THE HEADLESS HALF OF. Altium keeps ONE selection shared by the
// schematic and the PCB editors (Shift+Ctrl+X), so that `Tools » Select PCB
// Components` and then `Reposition Selected Components` places the parts IN THE
// ORDER THEY WERE SELECTED. KiCad 9 cross-probes one object at a time and has
// no ordered placement at all (R1, sourced). vikiCAD opens one document per
// window, so the shared state is made explicit instead of implicit: an ORDERED
// set of designators, built on one side, applied on the other, hashable and
// readable from the CLI and the IPC.
//
//   SELECTPCB <sch.vkd|.SchDoc> WHERE <query>   the schematic's symbols → the
//                                                board's components
//   SELECTPCB <sch.vkd|.SchDoc> REFS <r> …       the same from a list of refs
//   SELECTPCB                                   what the selection holds now
//   SELECTSCH <sch.vkd|.SchDoc> WHERE <query>   the reciprocal: a query on the
//                                                OPEN BOARD → the sheet's symbols
//   SELECTSCH <sch.vkd|.SchDoc> REFS <r> …
//   REPOSITION <x>,<y> …                        place in SELECTION ORDER (one
//                                                target per component)
//   ARRANGE <x1>,<y1> <x2>,<y2>                 arrange within a rectangle
//   CLASSPCB <name> [<sch file> WHERE <query>] a net class whose members are
//                                                exactly the nets of the selection
//
// The set is built from the QUERY language of M4 rather than by walking the
// drawing by hand: "select the block U3+C*" is an expression, so the same
// selection can be replayed by anyone, and a syntax error is reported with its
// position instead of silently selecting nothing.
//
// NO SCHEMATIC IS EVER MUTATED here: the sheet is opened read-only through the
// shared File>Open dispatch and only read. The board mutations (REPOSITION,
// ARRANGE) all run inside ONE TransactionScope, so a single undo restores the
// document byte for byte — the hash proof. CLASSPCB writes the DESIGN MODEL,
// which is a direct edit like layers (v1 choice) and is therefore NOT journaled;
// it changes no geometry and no DRC verdict.
namespace viki {
namespace {

QString pointText(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

// The placement is an exact translation, so a target and the measured anchor
// agree to rounding. A tolerance keeps the flag meaningful (it flips only when
// something really did not land where it was asked to).
bool samePoint(const Vec2d& a, const Vec2d& b)
{
    return std::abs(a.x - b.x) <= 1e-6 && std::abs(a.y - b.y) <= 1e-6;
}

QStringList sortedCopy(const QStringList& in)
{
    QStringList s = in;
    std::sort(s.begin(), s.end(), [](const QString& a, const QString& b) {
        const int ci = QString::compare(a, b, Qt::CaseInsensitive);
        return ci == 0 ? QString::compare(a, b) < 0 : ci < 0;
    });
    return s;
}

// A query over a schematic FILE: the headless form of "select that block".
struct SchRefs {
    QStringList refs;      // in match order
    QString summary;       // what the query matched
    QStringList allRefs;   // every component the sheet names, sorted (the yardstick)
    QString error;
};

SchRefs refsFromSchematic(const QString& path, const QString& expression)
{
    SchRefs out;
    OpenFileResult opened = openFileAny(path);
    if (!opened.ok || !opened.document) {
        out.error = QStringLiteral("cannot read %1: %2").arg(path, opened.error);
        return out;
    }
    const query::Parsed parsed = query::parse(expression);
    if (!parsed.ok()) {
        out.error = parsed.error.toString();
        return out;
    }
    const query::Result r = query::run(*opened.document, parsed, query::Domain::Auto);
    if (!r.ok) {
        out.error = r.error.toString();
        return out;
    }
    std::vector<EntityId> ids;
    ids.reserve(r.matches.size());
    for (const query::Match& m : r.matches)
        ids.push_back(m.id);
    out.refs = pcb::designatorsOf(*opened.document, ids);
    out.allRefs = sortedCopy(pcb::designatorsOf(*opened.document, opened.document->drawOrder()));
    out.summary = QStringLiteral("%1 object(s) matched, %2 component(s) named")
                      .arg(r.matches.size())
                      .arg(out.refs.size());
    for (const QString& w : r.warnings)
        out.summary += QStringLiteral(" · warning: %1").arg(w);
    return out;
}

// The same over the OPEN document (a board query for the reverse direction).
struct BoardRefs {
    QStringList refs;
    QString summary;
    QString error;
};

BoardRefs refsFromBoard(CommandContext& ctx, const QString& expression)
{
    BoardRefs out;
    const query::Parsed parsed = query::parse(expression);
    if (!parsed.ok()) {
        out.error = parsed.error.toString();
        return out;
    }
    const query::Result r = query::run(ctx.doc(), parsed, query::Domain::Auto);
    if (!r.ok) {
        out.error = r.error.toString();
        return out;
    }
    QStringList named;
    for (const query::Match& m : r.matches)
        named.push_back(m.component);
    pcb::CrossSelection ordered;
    ordered.set(named); // de-duplicated, first occurrence order
    out.refs = ordered.refs();
    out.summary = QStringLiteral("%1 object(s) matched, %2 component(s) named")
                      .arg(r.matches.size())
                      .arg(out.refs.size());
    return out;
}

// Mirrors the cross-selection onto the board: the board-side entity ids go into
// the ordinary SelectionSet so the canvas highlights exactly what the
// cross-selection names (the GUI command bar runs these very commands).
void applySelection(CommandContext& ctx, const QStringList& refs,
                    const std::vector<pcb::BoardComponent>& comps)
{
    ctx.crossSelection().set(refs);
    ctx.selection().clear();
    for (const QString& ref : ctx.crossSelection().refs()) {
        if (const pcb::BoardComponent* c = pcb::findComponent(comps, ref))
            for (const EntityId id : c->entities)
                ctx.selection().add(id);
    }
}

int selectedEntityCount(CommandContext& ctx, const std::vector<pcb::BoardComponent>& comps,
                        const QStringList& refs)
{
    int n = 0;
    for (const QString& ref : refs) {
        if (const pcb::BoardComponent* c = pcb::findComponent(comps, ref))
            n += int(c->entities.size());
    }
    (void)ctx;
    return n;
}

// A masked object is out of editing reach (M4). A component that has even one
// masked entity is therefore NOT placed as a whole: a half-moved footprint would
// be a lie about what a mask means.
bool anyMasked(CommandContext& ctx, const pcb::BoardComponent& c)
{
    for (const EntityId id : c.entities) {
        if (!ctx.mask().editable(id))
            return true;
    }
    return false;
}

// ------------------------------------------------------ the placement subject
//
// A placement command needs an ORDERED list of components, and two states can
// name them. Which one was used is PRINTED, never inferred:
//
//   1. the DOCUMENT selection, resolved into components in first-occurrence
//      order. Issue #15: `QUERY SELECT BelongsToComponent('D10')` selects the
//      six objects that ARE the part, and ALIGN already accepts it
//      (arrange::itemsFromSelection: a tagged entity designates its component
//      and the item carries ALL its entities). One selection must mean the same
//      subject in every placement command, so REPOSITION and ARRANGE use that
//      same rule instead of refusing a valid selection with a single-route
//      message. Moving the part with MOVE is NOT the equivalent gesture: MOVE
//      translates the entities and leaves the Components6 x/y table alone, so
//      the export would name the old origin.
//   2. the M3 cross-selection (SELECTPCB / SELECTSCH): ordered designators with
//      a digest — the Altium "Select PCB Components → Reposition" path.
//
// The ORDER of the two sources is ALIGN's order (CommandsArrange.cpp): the
// document selection first, the cross-selection as the fallback. That is not a
// detail:
//   * it is the only order that leaves BOTH paths reachable — nothing clears a
//     cross-selection, so making it win forever would strand the caller who did
//     one SELECTPCB and then wanted three ad-hoc parts;
//   * on the SELECTPCB path the two agree anyway: the command mirrors itself
//     into the selection, component by component, in the same order.
struct PlacementSubject {
    QStringList refs;  // in placement order, de-duplicated
    QString source;    // "the cross-selection" | "the document selection"
    QStringList notes; // what the selection held besides whole components
    QString error;     // non-empty: nothing to place, and why
};

// The routes out when nothing names a component: the two that BUILD a
// selection, and the one-part-at-a-time drag whose `from` point is the anchor
// the board itself reports.
QStringList noSubjectRoutes()
{
    return {QStringLiteral("  cross-selection: SELECTPCB <sch file> WHERE <query>   (or REFS <ref> …)"),
            QStringLiteral("  board selection: QUERY SELECT <query>   e.g. BelongsToComponent('D10')"),
            QStringLiteral("  one part only:   PCBDRAG COMPONENT <ref> <from x,y> <to x,y>   "
                           "(from = its anchor, the point SELECTPCB / REPOSITION print)")};
}

PlacementSubject placementSubject(CommandContext& ctx)
{
    PlacementSubject out;
    if (ctx.selection().isEmpty()) {
        if (!ctx.crossSelection().empty()) {
            out.source = QStringLiteral("the cross-selection");
            out.refs = ctx.crossSelection().refs();
            return out;
        }
        out.error = QStringLiteral("nothing to place — nothing is selected and the cross-selection "
                                   "is empty. Three ways to name what to place:");
        out.notes = noSubjectRoutes();
        return out;
    }

    int loose = 0;
    for (const EntityId id : ctx.selection().ids()) {
        const QString ref = pcb::componentOfEntity(ctx.doc(), id);
        if (ref.isEmpty()) {
            ++loose;
            continue;
        }
        if (!out.refs.contains(ref))
            out.refs.push_back(ref); // first occurrence order = the placement order
    }
    out.source = QStringLiteral("the document selection");
    if (out.refs.isEmpty()) {
        out.error = QStringLiteral("the %1 selected object(s) name no component — this command "
                                   "places PARTS, not loose objects:")
                        .arg(ctx.selection().size());
        out.notes << QStringLiteral("  MOVE / COPY translate loose objects; a part moved that way "
                                    "keeps its Components6 x/y, so the export would disagree");
        out.notes += noSubjectRoutes();
        return out;
    }
    // Both states set and naming different parts: the selection wins (the last
    // gesture), and that is SAID rather than left to be discovered.
    if (!ctx.crossSelection().empty()) {
        if (sortedCopy(out.refs) != ctx.crossSelection().sortedRefs())
            out.notes << QStringLiteral("  the cross-selection (%1) is also set and was NOT used: "
                                        "the document selection is the subject — clear the "
                                        "selection to place the cross-selection instead")
                             .arg(ctx.crossSelection().refs().join(QLatin1Char(' ')));
    }
    if (loose > 0)
        out.notes << QStringLiteral("  %1 selected object(s) belong to no component (a track, a "
                                    "wire, a free text…) — they are not placed")
                         .arg(loose);
    // A part is its ENTITY SET (M3), so naming ONE of its entities moves the
    // whole part. Said out loud, because that is more than the gesture looked
    // like it selected.
    const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(ctx.doc());
    for (const QString& ref : out.refs) {
        const pcb::BoardComponent* c = pcb::findComponent(comps, ref);
        if (!c)
            continue; // absent from the board: named by resolvePlaceable()
        int held = 0;
        for (const EntityId id : c->entities)
            if (ctx.selection().contains(id))
                ++held;
        if (held < int(c->entities.size()))
            out.notes << QStringLiteral("  %1: %2 of %3 entit(ies) selected — a component is its "
                                        "entity set, so the whole part moves")
                             .arg(ref)
                             .arg(held)
                             .arg(c->entities.size());
    }
    return out;
}

// Resolves the subject against the open board, naming every problem instead of
// placing what happens to resolve. Empty `error` means every component is
// placeable and `out` is in subject order. `storage` OWNS the components and
// must outlive `out`: the pointers alias it.
bool resolvePlaceable(CommandContext& ctx, const char* who, const PlacementSubject& subject,
                      std::vector<pcb::BoardComponent>& storage,
                      std::vector<const pcb::BoardComponent*>& out, QString& error)
{
    storage = pcb::boardComponents(ctx.doc());
    if (storage.empty()) {
        error = QStringLiteral("%1: the open document carries no pcb.comp tag — open the "
                               ".PcbDoc this selection is about")
                    .arg(QLatin1String(who));
        return false;
    }
    QStringList missing;
    QStringList masked;
    for (const QString& ref : subject.refs) {
        const pcb::BoardComponent* c = pcb::findComponent(storage, ref);
        if (!c) {
            missing.push_back(ref);
            continue;
        }
        if (anyMasked(ctx, *c)) {
            masked.push_back(ref);
            continue;
        }
        out.push_back(c);
    }
    if (!missing.isEmpty()) {
        error = QStringLiteral("%1: %2 selected component(s) are not on the open board: %3")
                    .arg(QLatin1String(who), QString::number(missing.size()),
                         missing.join(QLatin1Char(' ')));
        return false;
    }
    if (!masked.isEmpty()) {
        error = QStringLiteral("%1: %2 component(s) are masked and therefore non-editable: "
                               "%3 — lift the mask with QUERY UNMASK")
                    .arg(QLatin1String(who), QString::number(masked.size()),
                         masked.join(QLatin1Char(' ')));
        return false;
    }
    return true;
}

// The component table's ORIGIN follows the part. `pcb_components` rows carry the
// Components6 X/Y the .PcbDoc names (the part's origin, not the pad-bbox centre);
// `placeAll` translates the copper by `delta`, so the origin takes the same
// delta. Called inside the placement transaction: setPcbComponents is journaled
// (Document.cpp), so one undo restores geometry AND origin.
void shiftComponentOrigins(Document& doc, const std::vector<const pcb::BoardComponent*>& comps,
                           const std::vector<Vec2d>& targets)
{
    if (!doc.hasPcbComponents())
        return;
    QJsonObject table = doc.pcbComponents();
    QJsonArray rows = table.value(QStringLiteral("components")).toArray();
    bool changed = false;
    for (int r = 0; r < rows.size(); ++r) {
        QJsonObject row = rows.at(r).toObject();
        const QString designator = row.value(QStringLiteral("designator")).toString();
        for (size_t i = 0; i < comps.size(); ++i) {
            if (comps[i]->ref != designator)
                continue;
            const Vec2d delta = targets[i] - comps[i]->anchor;
            if (std::abs(delta.x) < 1e-12 && std::abs(delta.y) < 1e-12)
                break;
            row[QStringLiteral("x")] = row.value(QStringLiteral("x")).toDouble() + delta.x;
            row[QStringLiteral("y")] = row.value(QStringLiteral("y")).toDouble() + delta.y;
            rows.replace(r, row);
            changed = true;
            break;
        }
    }
    if (!changed)
        return;
    table[QStringLiteral("components")] = rows;
    doc.setPcbComponents(table);
}

// One transaction, one undo. Translates every entity of every component so that
// the component's anchor lands on `target`.
bool placeAll(CommandContext& ctx, const char* who,
              const std::vector<const pcb::BoardComponent*>& comps,
              const std::vector<Vec2d>& targets, QString& error)
{
    if (comps.size() != targets.size()) {
        error = QStringLiteral("internal: %1 components for %2 targets")
                    .arg(comps.size())
                    .arg(targets.size());
        return false;
    }
    TransactionScope tx(ctx.doc(), QLatin1String(who));
    for (size_t i = 0; i < comps.size(); ++i) {
        const Vec2d delta = targets[i] - comps[i]->anchor;
        for (const EntityId id : comps[i]->entities) {
            Entity* e = ctx.doc().beginModify(id);
            if (!e)
                continue;
            e->transform(Xform2d::translation(delta));
            ctx.doc().endModify(id);
        }
    }
    // The part's ORIGIN moves with its pads. Components6's X/Y is the origin the
    // .PcbDoc writer writes back and inspectComponent() reports; leaving it at
    // the old spot would make the exported board say one thing and its copper
    // another, and a re-import would then disagree with the board it came from.
    // Inside the transaction, so one undo puts the origin back too.
    shiftComponentOrigins(ctx.doc(), comps, targets);
    tx.commit();
    return true;
}

// ------------------------------------------------------------------ SELECTPCB

class SelectpcbCommand : public Command {
public:
    const char* name() const override { return "SELECTPCB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Text,
            QStringLiteral("SELECTPCB <sch.vkd|.SchDoc> WHERE <query> | REFS <ref> … | "
                           "[blank = the current cross-selection]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (text.isEmpty())
            return reportState(ctx, "SELECTPCB");

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString path = words.takeFirst();
        const QString verb = words.value(0).toUpper();
        if (verb != QLatin1String("WHERE") && verb != QLatin1String("REFS")) {
            ctx.info(QStringLiteral("SELECTPCB: expected WHERE <query> or REFS <ref> … after "
                                    "the schematic file (got '%1')")
                         .arg(words.value(0)));
            return Step::cancelled();
        }
        words.removeFirst();

        QStringList refs;
        QString summary;
        QStringList sheetRefs;
        if (verb == QLatin1String("WHERE")) {
            const QString expression = words.join(QLatin1Char(' ')).trimmed();
            if (expression.isEmpty()) {
                ctx.info(QStringLiteral("SELECTPCB WHERE: give a query, e.g. IsSymbol"));
                return Step::cancelled();
            }
            const SchRefs r = refsFromSchematic(path, expression);
            if (!r.error.isEmpty()) {
                ctx.info(QStringLiteral("SELECTPCB: %1").arg(r.error));
                return Step::cancelled();
            }
            refs = r.refs;
            summary = r.summary;
            sheetRefs = r.allRefs;
        } else {
            // REFS: the names as typed; the sheet is still opened so the report
            // can state whether each name exists on it.
            OpenFileResult opened = openFileAny(path);
            if (!opened.ok || !opened.document) {
                ctx.info(QStringLiteral("SELECTPCB: cannot read %1: %2").arg(path, opened.error));
                return Step::cancelled();
            }
            refs = words;
            summary = QStringLiteral("%1 name(s) given").arg(refs.size());
            sheetRefs = sortedCopy(pcb::designatorsOf(*opened.document, opened.document->drawOrder()));
        }

        const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(ctx.doc());
        if (comps.empty()) {
            ctx.info(QStringLiteral("SELECTPCB: the open document carries no pcb.comp tag — open "
                                    "the .PcbDoc first, then cross-select the sheet against it"));
            return Step::cancelled();
        }

        QStringList onBoard;
        QStringList missing;
        for (const QString& ref : refs) {
            if (pcb::findComponent(comps, ref))
                onBoard.push_back(ref);
            else
                missing.push_back(ref);
        }
        applySelection(ctx, onBoard, comps);

        ctx.info(QStringLiteral("SELECTPCB %1 · %2").arg(QFileInfo(path).fileName(), summary));
        ctx.info(QStringLiteral("  named by the sheet (%1, sorted): %2")
                     .arg(refs.size())
                     .arg(sortedCopy(refs).join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  on the board      (%1, sorted): %2")
                     .arg(onBoard.size())
                     .arg(sortedCopy(onBoard).join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  named by the sheet, absent from the board (%1): %2")
                     .arg(missing.size())
                     .arg(missing.isEmpty() ? QStringLiteral("—") : missing.join(QLatin1Char(' '))));
        if (!sheetRefs.isEmpty())
            ctx.info(QStringLiteral("  the sheet draws %1 distinct designator(s); the board "
                                    "drawing carries %2")
                         .arg(sheetRefs.size())
                         .arg(comps.size()));
        ctx.info(QStringLiteral("  selection order: %1")
                     .arg(ctx.crossSelection().refs().join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  selection digest %1  (%2 component(s), %3 board entities)")
                     .arg(ctx.crossSelection().digest())
                     .arg(ctx.crossSelection().size())
                     .arg(selectedEntityCount(ctx, comps, ctx.crossSelection().refs())));
        return Step::done();
    }

    // The state itself, readable from the CLI and the IPC: order, set, digest.
    static Step reportState(CommandContext& ctx, const char* who)
    {
        const pcb::CrossSelection& sel = ctx.crossSelection();
        if (sel.empty()) {
            ctx.info(QStringLiteral("%1: the cross-selection is empty — build it with "
                                    "SELECTPCB <sch file> WHERE <query>")
                         .arg(QLatin1String(who)));
            return Step::done();
        }
        const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(ctx.doc());
        ctx.info(QStringLiteral("cross-selection: %1 component(s), digest %2")
                     .arg(sel.size())
                     .arg(sel.digest()));
        ctx.info(QStringLiteral("  in selection order: %1").arg(sel.refs().join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  as a set (sorted):  %1").arg(sel.sortedRefs().join(QLatin1Char(' '))));
        QStringList anchors;
        int onBoard = 0;
        for (const QString& ref : sel.refs()) {
            if (const pcb::BoardComponent* c = pcb::findComponent(comps, ref)) {
                ++onBoard;
                anchors << QStringLiteral("%1 at %2").arg(ref, pointText(c->anchor));
            }
        }
        ctx.info(QStringLiteral("  on the open board: %1/%2%3")
                     .arg(onBoard)
                     .arg(sel.size())
                     .arg(anchors.isEmpty() ? QString() : QStringLiteral(" — ") + anchors.join(QStringLiteral(" · "))));
        if (onBoard == 0)
            ctx.info(QStringLiteral("  (no pcb.comp tag in the open document: the anchors cannot be "
                                    "read — open the .PcbDoc)"));
        return Step::done();
    }
};

// ------------------------------------------------------------------ SELECTSCH

class SelectschCommand : public Command {
public:
    const char* name() const override { return "SELECTSCH"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Text,
            QStringLiteral("SELECTSCH <sch.vkd|.SchDoc> WHERE <board query> | REFS <ref> … | "
                           "[blank = the current cross-selection]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (text.isEmpty())
            return SelectpcbCommand::reportState(ctx, "SELECTSCH");

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString path = words.takeFirst();
        const QString verb = words.value(0).toUpper();
        if (verb != QLatin1String("WHERE") && verb != QLatin1String("REFS")) {
            ctx.info(QStringLiteral("SELECTSCH: expected WHERE <board query> or REFS <ref> … "
                                    "after the schematic file (got '%1')")
                         .arg(words.value(0)));
            return Step::cancelled();
        }
        words.removeFirst();

        QStringList refs;
        QString summary;
        if (verb == QLatin1String("WHERE")) {
            const QString expression = words.join(QLatin1Char(' ')).trimmed();
            if (expression.isEmpty()) {
                ctx.info(QStringLiteral("SELECTSCH WHERE: give a board query, e.g. "
                                        "BelongsToComponent('U3')"));
                return Step::cancelled();
            }
            const BoardRefs r = refsFromBoard(ctx, expression);
            if (!r.error.isEmpty()) {
                ctx.info(QStringLiteral("SELECTSCH: %1").arg(r.error));
                return Step::cancelled();
            }
            refs = r.refs;
            summary = r.summary;
        } else {
            refs = words;
            summary = QStringLiteral("%1 name(s) given").arg(refs.size());
        }

        OpenFileResult opened = openFileAny(path);
        if (!opened.ok || !opened.document) {
            ctx.info(QStringLiteral("SELECTSCH: cannot read %1: %2").arg(path, opened.error));
            return Step::cancelled();
        }

        // The reciprocal direction: every designator is looked up ON THE SHEET.
        const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(ctx.doc());
        QStringList onSheet;
        QStringList missing;
        QStringList lines;
        for (const QString& ref : refs) {
            std::vector<EntityId> ids;
            for (const EntityId id : opened.document->drawOrder()) {
                const Entity* e = opened.document->entity(id);
                if (e && e->extra().value(QStringLiteral("sch.comp")).toString() == ref)
                    ids.push_back(id);
            }
            if (ids.empty()) {
                missing.push_back(ref);
                continue;
            }
            onSheet.push_back(ref);
            QStringList idText;
            for (const EntityId id : ids)
                idText << QString::number(id);
            lines << QStringLiteral("  %1 → %2 sheet entit(ies) [%3]")
                         .arg(ref)
                         .arg(ids.size())
                         .arg(idText.join(QLatin1Char(' ')));
        }

        applySelection(ctx, onSheet, comps);

        const QStringList allSheet = sortedCopy(
            pcb::designatorsOf(*opened.document, opened.document->drawOrder()));
        ctx.info(QStringLiteral("SELECTSCH %1 · %2").arg(QFileInfo(path).fileName(), summary));
        ctx.info(QStringLiteral("  selected (%1, sorted): %2")
                     .arg(onSheet.size())
                     .arg(sortedCopy(onSheet).join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  named on the board, absent from the sheet (%1): %2")
                     .arg(missing.size())
                     .arg(missing.isEmpty() ? QStringLiteral("—") : missing.join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  the sheet names %1 component(s)").arg(allSheet.size()));
        for (const QString& line : lines)
            ctx.info(line);
        ctx.info(QStringLiteral("  selection order: %1")
                     .arg(ctx.crossSelection().refs().join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  selection digest %1")
                     .arg(ctx.crossSelection().digest()));
        return Step::done();
    }
};

// ----------------------------------------------------------------- REPOSITION

class RepositionCommand : public Command {
public:
    const char* name() const override { return "REPOSITION"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("REPOSITION <x>,<y> … (one target per selected "
                                         "component, in selection order, <x>,<y>):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        const PlacementSubject subject = placementSubject(ctx);
        if (!subject.error.isEmpty()) {
            ctx.info(QStringLiteral("REPOSITION: %1").arg(subject.error));
            for (const QString& note : subject.notes)
                ctx.info(note);
            return Step::cancelled();
        }

        std::vector<Vec2d> targets;
        for (const QString& token : text.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
            const auto p = parsePointToken(token, ctx.lastPoint(), ctx.unitFactor());
            if (!p) {
                ctx.info(QStringLiteral("REPOSITION: '%1' is not a point (use <x>,<y>)").arg(token));
                return Step::cancelled();
            }
            targets.push_back(*p);
        }
        if (int(targets.size()) != subject.refs.size()) {
            ctx.info(QStringLiteral("REPOSITION: %1 component(s) selected, %2 point(s) given — "
                                    "one target per component, in selection order (%3)")
                         .arg(subject.refs.size())
                         .arg(targets.size())
                         .arg(subject.refs.join(QLatin1Char(' '))));
            // The same line carries the anchor each part is at, which is exactly
            // what PCBDRAG COMPONENT needs as its `from` point: a route out that
            // does not have to be derived by hand.
            const std::vector<pcb::BoardComponent> where = pcb::boardComponents(ctx.doc());
            QStringList anchors;
            for (const QString& ref : subject.refs) {
                if (const pcb::BoardComponent* c = pcb::findComponent(where, ref))
                    anchors << QStringLiteral("%1 at %2").arg(ref, pointText(c->anchor));
            }
            if (!anchors.isEmpty())
                ctx.info(QStringLiteral("  in placement order, with the anchor PCBDRAG COMPONENT "
                                        "takes: %1")
                             .arg(anchors.join(QStringLiteral(" · "))));
            return Step::cancelled();
        }

        std::vector<pcb::BoardComponent> storage;
        std::vector<const pcb::BoardComponent*> comps;
        QString error;
        if (!resolvePlaceable(ctx, "REPOSITION", subject, storage, comps, error)) {
            ctx.info(error);
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("REPOSITION: subject = %1 — %2 component(s) in placement order")
                     .arg(subject.source)
                     .arg(comps.size()));
        for (const QString& note : subject.notes)
            ctx.info(note);

        QStringList intent;
        for (size_t i = 0; i < comps.size(); ++i)
            intent << QStringLiteral("  %1. %2 %3 → %4")
                          .arg(i + 1)
                          .arg(comps[i]->ref, pointText(comps[i]->anchor),
                               pointText(targets[i]));

        if (!placeAll(ctx, "REPOSITION", comps, targets, error)) {
            ctx.info(QStringLiteral("REPOSITION: %1").arg(error));
            return Step::cancelled();
        }
        ctx.setLastPoint(targets.back());

        // MEASURED, not intended: the anchors are re-read from the document after
        // the commit. That is what makes the order a proof instead of a claim.
        const std::vector<pcb::BoardComponent> after = pcb::boardComponents(ctx.doc());
        ctx.info(QStringLiteral("REPOSITION: %1 component(s) placed, one undo restores the board")
                     .arg(comps.size()));
        for (const QString& line : intent)
            ctx.info(line);
        QStringList order;
        QStringList measured;
        for (size_t i = 0; i < comps.size(); ++i) {
            order << comps[i]->ref;
            const pcb::BoardComponent* c = pcb::findComponent(after, comps[i]->ref);
            measured << QStringLiteral("%1 %2").arg(comps[i]->ref)
                            .arg(c ? pointText(c->anchor) : QStringLiteral("(missing)"));
        }
        ctx.info(QStringLiteral("  placement order: %1").arg(order.join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  measured after the commit: %1").arg(measured.join(QStringLiteral(" · "))));
        return Step::done();
    }
};

// -------------------------------------------------------------------- ARRANGE

class ArrangeCommand : public Command {
public:
    const char* name() const override { return "ARRANGE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("ARRANGE <x1>,<y1> <x2>,<y2> (the rectangle the "
                                         "selection is arranged in, a diagonal):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        const QStringList tokens = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (tokens.size() != 2) {
            ctx.info(QStringLiteral("ARRANGE: give the rectangle as two opposite corners, "
                                    "<x1>,<y1> <x2>,<y2>"));
            return Step::cancelled();
        }
        const auto a = parsePointToken(tokens.at(0), ctx.lastPoint(), ctx.unitFactor());
        const auto b = parsePointToken(tokens.at(1), ctx.lastPoint(), ctx.unitFactor());
        if (!a || !b) {
            ctx.info(QStringLiteral("ARRANGE: '%1' is not a point")
                         .arg(!a ? tokens.at(0) : tokens.at(1)));
            return Step::cancelled();
        }
        const double x1 = std::min(a->x, b->x), x2 = std::max(a->x, b->x);
        const double y1 = std::min(a->y, b->y), y2 = std::max(a->y, b->y);
        const double w = x2 - x1, h = y2 - y1;
        if (w <= 0.0 || h <= 0.0) {
            ctx.info(QStringLiteral("ARRANGE: the rectangle has no area (%1 by %2 mm)")
                         .arg(w, 0, 'f', 3)
                         .arg(h, 0, 'f', 3));
            return Step::cancelled();
        }

        const PlacementSubject subject = placementSubject(ctx);
        if (!subject.error.isEmpty()) {
            ctx.info(QStringLiteral("ARRANGE: %1").arg(subject.error));
            for (const QString& note : subject.notes)
                ctx.info(note);
            return Step::cancelled();
        }

        std::vector<pcb::BoardComponent> storage;
        std::vector<const pcb::BoardComponent*> comps;
        QString error;
        if (!resolvePlaceable(ctx, "ARRANGE", subject, storage, comps, error)) {
            ctx.info(error);
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("ARRANGE: subject = %1 — %2 component(s)")
                     .arg(subject.source)
                     .arg(comps.size()));
        for (const QString& note : subject.notes)
            ctx.info(note);

        // Row-major from the TOP-LEFT corner, in selection order: the same reading
        // order a person places a block in. Cell centres, so every target is
        // strictly inside the rectangle.
        const int n = int(comps.size());
        const int cols = std::max(1, int(std::ceil(std::sqrt(double(n)))));
        const int rows = (n + cols - 1) / cols;
        std::vector<Vec2d> targets;
        targets.reserve(size_t(n));
        for (int i = 0; i < n; ++i) {
            const int row = i / cols;
            const int col = i % cols;
            targets.push_back(Vec2d{x1 + (double(col) + 0.5) * w / double(cols),
                                    y2 - (double(row) + 0.5) * h / double(rows)});
        }

        if (!placeAll(ctx, "ARRANGE", comps, targets, error)) {
            ctx.info(QStringLiteral("ARRANGE: %1").arg(error));
            return Step::cancelled();
        }
        ctx.setLastPoint(Vec2d{x2, y1});

        const std::vector<pcb::BoardComponent> after = pcb::boardComponents(ctx.doc());
        ctx.info(QStringLiteral("ARRANGE: %1 component(s) in a %2 x %3 mm rectangle, "
                                "%4 column(s) x %5 row(s)")
                     .arg(n)
                     .arg(w, 0, 'f', 3)
                     .arg(h, 0, 'f', 3)
                     .arg(cols)
                     .arg(rows));
        std::vector<Vec2d> centres;
        for (int i = 0; i < n; ++i) {
            const pcb::BoardComponent* c = pcb::findComponent(after, comps[i]->ref);
            const Vec2d p = c ? c->anchor : Vec2d{0.0, 0.0};
            centres.push_back(p);
            const bool inside = p.x >= x1 && p.x <= x2 && p.y >= y1 && p.y <= y2;
            ctx.info(QStringLiteral("  %1. %2 %3 %4 · inside %5 · nearest edge %6 mm")
                         .arg(i + 1)
                         .arg(comps[i]->ref, pointText(p))
                         .arg(samePoint(targets[size_t(i)], p) ? QStringLiteral("(= target)")
                                                             : QStringLiteral("(!= target)"))
                         .arg(inside ? QStringLiteral("yes") : QStringLiteral("NO"))
                         .arg(std::min(std::min(p.x - x1, x2 - p.x), std::min(p.y - y1, y2 - p.y)),
                              0, 'f', 3));
        }
        // Distances: consecutive in selection order, then the extremes over every
        // pair — documented, not averaged.
        QStringList steps;
        double pairMin = -1.0, pairMax = -1.0;
        for (int i = 0; i < n; ++i) {
            if (i + 1 < n) {
                steps << QStringLiteral("%1→%2 %3")
                             .arg(comps[size_t(i)]->ref, comps[size_t(i + 1)]->ref)
                             .arg(centres[size_t(i)].distanceTo(centres[size_t(i + 1)]), 0, 'f', 3);
            }
            for (int j = i + 1; j < n; ++j) {
                const double d = centres[size_t(i)].distanceTo(centres[size_t(j)]);
                pairMin = pairMin < 0.0 ? d : std::min(pairMin, d);
                pairMax = pairMax < 0.0 ? d : std::max(pairMax, d);
            }
        }
        if (!steps.isEmpty())
            ctx.info(QStringLiteral("  distances along the selection order (mm): %1")
                         .arg(steps.join(QStringLiteral(" · "))));
        if (pairMin >= 0.0)
            ctx.info(QStringLiteral("  smallest / largest centre distance (mm): %1 / %2")
                         .arg(pairMin, 0, 'f', 3)
                         .arg(pairMax, 0, 'f', 3));
        // Honest boundary: the rectangle bounds the CENTRES. The bodies are as big
        // as the footprints are, and one is printed so the reader can judge.
        double body = 0.0;
        for (const pcb::BoardComponent* c : comps)
            body = std::max(body, std::max(c->padBounds.width(), c->padBounds.height()));
        ctx.info(QStringLiteral("  the rectangle bounds the component CENTRES; the largest "
                                "footprint spans %1 mm, so a body can exceed it by that much")
                     .arg(body, 0, 'f', 3));
        return Step::done();
    }
};

// ------------------------------------------------------------------- CLASSPCB

class ClasspcbCommand : public Command {
public:
    const char* name() const override { return "CLASSPCB"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("CLASSPCB <name> [<sch.vkd|.SchDoc> WHERE <query>] "
                                         "[blank selection = the current cross-selection]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (words.isEmpty()) {
            ctx.info(QStringLiteral("CLASSPCB: give the class name (and optionally a schematic "
                                    "file + WHERE <query> to build the selection)"));
            return Step::cancelled();
        }
        const QString name = words.takeFirst();

        const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(ctx.doc());
        if (comps.empty()) {
            ctx.info(QStringLiteral("CLASSPCB: the open document carries no pcb.comp tag — open "
                                    "the board the class is about"));
            return Step::cancelled();
        }

        if (!words.isEmpty()) {
            const QString path = words.takeFirst();
            const QString verb = words.value(0).toUpper();
            if (verb != QLatin1String("WHERE")) {
                ctx.info(QStringLiteral("CLASSPCB: after the schematic file, expected WHERE "
                                        "<query> (got '%1')")
                             .arg(words.value(0)));
                return Step::cancelled();
            }
            words.removeFirst();
            const QString expression = words.join(QLatin1Char(' ')).trimmed();
            if (expression.isEmpty()) {
                ctx.info(QStringLiteral("CLASSPCB WHERE: give a query, e.g. IsSymbol And "
                                        "InNet('GND')"));
                return Step::cancelled();
            }
            const SchRefs r = refsFromSchematic(path, expression);
            if (!r.error.isEmpty()) {
                ctx.info(QStringLiteral("CLASSPCB: %1").arg(r.error));
                return Step::cancelled();
            }
            QStringList onBoard;
            for (const QString& ref : r.refs) {
                if (pcb::findComponent(comps, ref))
                    onBoard.push_back(ref);
                else
                    ctx.info(QStringLiteral("  %1 is named by the sheet but not on the board").arg(ref));
            }
            applySelection(ctx, onBoard, comps);
            ctx.info(QStringLiteral("CLASSPCB: selection built from %1 · %2")
                         .arg(QFileInfo(path).fileName(), r.summary));
        }

        const QStringList refs = ctx.crossSelection().refs();
        if (refs.isEmpty()) {
            ctx.info(QStringLiteral("CLASSPCB: the cross-selection is empty — build it with "
                                    "SELECTPCB <sch file> WHERE <query>, or name it here"));
            return Step::cancelled();
        }

        // The members are EXACTLY the nets of the selected components: every pad's
        // pcb.net, once, sorted. No class name is invented and no net is added
        // because it "usually" belongs with the others.
        QStringList members;
        int pads = 0;
        for (const QString& ref : refs) {
            const pcb::BoardComponent* c = pcb::findComponent(comps, ref);
            if (!c)
                continue;
            pads += c->pads;
            for (const QString& net : c->nets) {
                if (!members.contains(net))
                    members.push_back(net);
            }
        }
        members = sortedCopy(members);
        if (members.isEmpty()) {
            ctx.info(QStringLiteral("CLASSPCB: the selection names no netted pad (%1 pad(s) over "
                                    "%2 component(s)) — a class with no member would be noise")
                         .arg(pads)
                         .arg(refs.size()));
            return Step::cancelled();
        }

        // The design model, read and rewritten through the S6/M5a functions. The
        // clearance matrix that sits beside the sets is carried through untouched.
        pcb::NetClassSet classes;
        pcb::RuleLibrary lib;
        pcb::ClearanceMatrix matrix;
        const QJsonObject design = ctx.doc().pcbDesign();
        if (!design.isEmpty())
            pcb::pcbDesignFromJson(design, classes, lib, matrix);

        pcb::NetClass* existing = nullptr;
        for (pcb::NetClass& c : classes.classes) {
            if (c.name == name) {
                existing = &c;
                break;
            }
        }
        if (existing && existing->kind != pcb::ClassKind::Net) {
            ctx.info(QStringLiteral("CLASSPCB: a %1 class named '%2' already exists — this "
                                    "command only creates net classes")
                         .arg(pcb::classKindName(existing->kind), name));
            return Step::cancelled();
        }

        int previous = 0;
        if (existing) {
            previous = int(existing->members.size());
            existing->members = members;
        } else {
            pcb::NetClass nc;
            nc.name = name;
            nc.code = pcb::classKindCode(pcb::ClassKind::Net);
            nc.kind = pcb::ClassKind::Net;
            nc.superClass = false;
            nc.autoGenerated = false;
            nc.members = members;
            classes.classes.push_back(nc);
        }
        ctx.doc().setPcbDesign(pcb::pcbDesignToJson(classes, lib, matrix));

        ctx.info(QStringLiteral("CLASSPCB '%1' — %2 net member(s) from %3 component(s), %4 pad(s)")
                     .arg(name)
                     .arg(members.size())
                     .arg(refs.size())
                     .arg(pads));
        ctx.info(QStringLiteral("  selection order: %1").arg(refs.join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  members (sorted, exactly the selection's nets): %1")
                     .arg(members.join(QLatin1Char(' '))));
        if (previous > 0)
            ctx.info(QStringLiteral("  the class existed: %1 member(s) before, %2 now")
                         .arg(previous)
                         .arg(members.size()));
        if (design.isEmpty())
            ctx.info(QStringLiteral("  the document had no design model: this class is the first "
                                    "one in it"));
        ctx.info(QStringLiteral("  the design model is a direct edit (not journaled — v1 choice, "
                                "like layers): it changes no geometry and no DRC verdict"));
        return Step::done();
    }
};

// =================================================================== E5 — the link
//
// M3 built the correspondence and could only report it to a terminal. E5 is the
// same correspondence made VISIBLE: the sheet and the board side by side, one
// click travelling both ways, a net lit on both, and the parts that do not meet
// named in both views. The GUI owns the second canvas; these four commands are
// the vocabulary, and every correspondence they print comes from
// core/pcb/CrossSelect — the view copies, it never recomputes.

namespace {

// Which of the two documents is the sheet and which is the board, named. `error`
// says why there is no link instead of letting a caller silently link a board to
// a board.
struct LinkedDocs {
    const Document* sheet = nullptr;
    const Document* board = nullptr;
    QString error;
};

LinkedDocs classifyLink(const Document& primary, const Document* companion)
{
    LinkedDocs out;
    const pcb::DocSide ps = pcb::sideOf(primary);
    const pcb::DocSide cs = companion ? pcb::sideOf(*companion) : pcb::DocSide::None;
    if (!companion) {
        out.error = QStringLiteral("no companion view is open — open the other side first "
                                   "(Companion <file>), or give the file: XLINK <file>");
        return out;
    }
    if (ps == pcb::DocSide::Sheet && cs == pcb::DocSide::Board) {
        out.sheet = &primary;
        out.board = companion;
    } else if (ps == pcb::DocSide::Board && cs == pcb::DocSide::Sheet) {
        out.board = &primary;
        out.sheet = companion;
    } else {
        out.error = QStringLiteral("a link needs one sheet and one board: the open document is a "
                                   "%1 and the companion is a %2")
                        .arg(QLatin1String(pcb::sideName(ps)),
                             QLatin1String(pcb::sideName(cs)));
    }
    return out;
}

// The gap, printed once so both channels (command bar, CLI) read the same thing.
void reportGap(CommandContext& ctx, const pcb::LinkGap& gap)
{
    ctx.info(QStringLiteral("  designators: %1 on the sheet, %2 on the board — %3 matched exactly")
                 .arg(gap.sheetRefs)
                 .arg(gap.boardRefs)
                 .arg(gap.matched));
    ctx.info(QStringLiteral("  drawn on the sheet, absent from the board (%1): %2")
                 .arg(gap.sheetOnly.size())
                 .arg(gap.sheetOnly.isEmpty() ? QStringLiteral("—")
                                              : gap.sheetOnly.join(QLatin1Char(' '))));
    ctx.info(QStringLiteral("  drawn on the board, absent from the sheet (%1): %2")
                 .arg(gap.boardOnly.size())
                 .arg(gap.boardOnly.isEmpty() ? QStringLiteral("—")
                                              : gap.boardOnly.join(QLatin1Char(' '))));
    if (!gap.nearMisses.empty()) {
        QStringList pairs;
        for (const pcb::LinkGapPair& p : gap.nearMisses)
            pairs << QStringLiteral("%1 (sheet) = %2 (board)").arg(p.sheet, p.board);
        ctx.info(QStringLiteral("  the same part spelled differently (%1): %2 — the gap is real "
                                "until one drawing is fixed; nothing here guesses")
                     .arg(gap.nearMisses.size())
                     .arg(pairs.join(QStringLiteral(" · "))));
    }
}

// The one funnel every selection goes through: the ordered designators, the
// entities they own on the open document (mirrored into the ordinary selection
// so the canvas paints them), and the same refs handed to the view for the
// companion side. Returns how many entities the OPEN document highlighted.
int applyLinkedSelection(CommandContext& ctx, const QStringList& refs)
{
    ctx.crossSelection().set(refs);
    ctx.selection().clear();
    int n = 0;
    for (const QString& ref : ctx.crossSelection().refs()) {
        for (const EntityId id : pcb::entitiesOfComponent(ctx.doc(), ref)) {
            ctx.selection().add(id);
            ++n;
        }
    }
    if (ctx.link())
        ctx.link()->linkSelect(ctx.crossSelection().refs());
    return n;
}

} // namespace

// ------------------------------------------------------------------ XLINK
class XlinkCommand : public Command {
public:
    const char* name() const override { return "XLINK"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("XLINK [<sch.vkd|.SchDoc|.PcbDoc>] "
                                         "[blank = the open document and its companion]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        std::unique_ptr<Document> other;
        const Document* companion = nullptr;
        if (!text.isEmpty()) {
            OpenFileResult opened = openFileAny(text);
            if (!opened.ok || !opened.document) {
                ctx.info(QStringLiteral("XLINK: cannot read %1: %2").arg(text, opened.error));
                return Step::cancelled();
            }
            other = std::move(opened.document);
            companion = other.get();
        } else if (ctx.link()) {
            companion = ctx.link()->linkCompanion();
        }

        const LinkedDocs pair = classifyLink(ctx.doc(), companion);
        if (!pair.error.isEmpty()) {
            ctx.info(QStringLiteral("XLINK: %1").arg(pair.error));
            return Step::cancelled();
        }

        const pcb::LinkGap gap = pcb::linkGap(*pair.sheet, *pair.board);
        ctx.info(QStringLiteral("XLINK: sheet ↔ board, read from the drawings' own tags"));
        reportGap(ctx, gap);

        // The nets, counted by the builders the two NETLIST modes use: nothing
        // is recalculated here that a report already prints.
        const sch::Netlist nl = sch::buildNetlist(*pair.sheet);
        const pcb::Connectivity cn = pcb::buildConnectivity(*pair.board);
        QStringList boardNets;
        for (const pcb::NetNode& n : cn.nets)
            boardNets.push_back(n.name);
        int common = 0;
        QStringList commonNames;
        for (const sch::NetEntry& n : nl.nets) {
            if (boardNets.contains(n.name)) {
                ++common;
                commonNames.push_back(n.name);
            }
        }
        ctx.info(QStringLiteral("  nets: %1 on the sheet, %2 on the board, %3 with the same name "
                                "on both")
                     .arg(nl.stats.nets)
                     .arg(cn.nets.size())
                     .arg(common));
        if (common > 0)
            ctx.info(QStringLiteral("  shared names (first 12): %1")
                         .arg(QStringList(commonNames.mid(0, 12)).join(QLatin1Char(' '))));

        const pcb::CrossSelection& sel = ctx.crossSelection();
        if (!sel.empty()) {
            ctx.info(QStringLiteral("  cross-selection: %1 component(s), digest %2")
                         .arg(sel.size())
                         .arg(sel.digest()));
        } else {
            ctx.info(QStringLiteral("  cross-selection: empty — XSELECT builds it from a click's "
                                    "worth of designators"));
        }
        ctx.info(QStringLiteral("  the gap is what both views badge: it is reported here, painted in "
                                "each canvas, and readable through `query ui`"));
        return Step::done();
    }
};

// ----------------------------------------------------------------- XSELECT
class XselectCommand : public Command {
public:
    const char* name() const override { return "XSELECT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("XSELECT REFS <ref> … | WHERE <query> | "
                                         "[blank = the current cross-selection]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (text.isEmpty())
            return SelectpcbCommand::reportState(ctx, "XSELECT");

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const QString verb = words.takeFirst().toUpper();
        QStringList refs;
        QString summary;
        if (verb == QLatin1String("REFS")) {
            refs = words;
            summary = QStringLiteral("%1 name(s) given").arg(refs.size());
        } else if (verb == QLatin1String("WHERE")) {
            const QString expression = words.join(QLatin1Char(' ')).trimmed();
            if (expression.isEmpty()) {
                ctx.info(QStringLiteral("XSELECT WHERE: give a query, e.g. IsPin And InNet('GND')"));
                return Step::cancelled();
            }
            const query::Parsed parsed = query::parse(expression);
            if (!parsed.ok()) {
                ctx.info(QStringLiteral("XSELECT: %1").arg(parsed.error.toString()));
                return Step::cancelled();
            }
            const query::Result r = query::run(ctx.doc(), parsed, query::Domain::Auto);
            if (!r.ok) {
                ctx.info(QStringLiteral("XSELECT: %1").arg(r.error.toString()));
                return Step::cancelled();
            }
            std::vector<EntityId> ids;
            for (const query::Match& m : r.matches)
                ids.push_back(m.id);
            refs = pcb::designatorsOf(ctx.doc(), ids); // sch.comp
            if (refs.isEmpty()) {
                QStringList named;
                for (const EntityId id : ids) {
                    const QString ref = pcb::componentOfEntity(ctx.doc(), id);
                    if (!ref.isEmpty() && !named.contains(ref))
                        named.push_back(ref);
                }
                refs = named; // a board query (pcb.comp)
            }
            summary = QStringLiteral("%1 object(s) matched, %2 component(s) named")
                          .arg(r.matches.size())
                          .arg(refs.size());
        } else {
            ctx.info(QStringLiteral("XSELECT: expected REFS <ref> … or WHERE <query> (got '%1')")
                         .arg(verb));
            return Step::cancelled();
        }

        if (refs.isEmpty()) {
            ctx.info(QStringLiteral("XSELECT: nothing selected — the query named no component"));
            return Step::cancelled();
        }

        const int primary = applyLinkedSelection(ctx, refs);
        ctx.info(QStringLiteral("XSELECT: %1").arg(summary));
        ctx.info(QStringLiteral("  selection order: %1")
                     .arg(ctx.crossSelection().refs().join(QLatin1Char(' '))));
        ctx.info(QStringLiteral("  selection digest %1").arg(ctx.crossSelection().digest()));
        ctx.info(QStringLiteral("  on the open %1: %2 entit(ies) highlighted")
                     .arg(QLatin1String(pcb::sideName(pcb::sideOf(ctx.doc()))))
                     .arg(primary));

        if (const LinkHook* hook = ctx.link()) {
            if (const Document* other = hook->linkCompanion()) {
                int n = 0;
                QStringList missing;
                for (const QString& ref : ctx.crossSelection().refs()) {
                    const std::vector<EntityId> ids = pcb::entitiesOfComponent(*other, ref);
                    if (ids.empty())
                        missing.push_back(ref);
                    n += int(ids.size());
                }
                const pcb::DocSide os = pcb::sideOf(*other);
                ctx.info(QStringLiteral("  on the companion %1: %2 entit(ies) highlighted")
                             .arg(QLatin1String(pcb::sideName(os)))
                             .arg(n));
                // The designator that only one side spells is exactly the gap of
                // the card, so a selection is where it becomes impossible to miss.
                if (!missing.isEmpty())
                    ctx.info(QStringLiteral("  the companion %1 does not draw (%2): %3 — this is the "
                                            "link gap, not a selection bug")
                                 .arg(QLatin1String(pcb::sideName(os)))
                                 .arg(missing.size())
                                 .arg(missing.join(QLatin1Char(' '))));
            }
        } else {
            ctx.info(QStringLiteral("  no companion view: the selection is built and reported; the "
                                    "other side follows when one is open"));
        }
        return Step::done();
    }
};

// -------------------------------------------------------------------- XNET
class XnetCommand : public Command {
public:
    const char* name() const override { return "XNET"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("XNET <net name> [blank = clear the highlight]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QString name;
        if (v.kind == InputValue::Kind::Text)
            name = v.text.trimmed();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (name.isEmpty()) {
            ctx.selection().clear();
            if (ctx.link())
                ctx.link()->linkNet(QString(), 0, 0);
            ctx.info(QStringLiteral("XNET: highlight cleared"));
            return Step::done();
        }

        const pcb::DocSide ps = pcb::sideOf(ctx.doc());
        if (ps == pcb::DocSide::None) {
            ctx.info(QStringLiteral("XNET: the open document is neither a sheet nor a board"));
            return Step::cancelled();
        }

        auto hitOf = [](const Document& doc, const QString& net) {
            return pcb::sideOf(doc) == pcb::DocSide::Sheet ? pcb::netOnSheet(doc, net)
                                                          : pcb::netOnBoard(doc, net);
        };

        const pcb::NetHit primary = hitOf(ctx.doc(), name);
        if (!primary.found) {
            ctx.info(QStringLiteral("XNET: no net named '%1' on the open %2")
                         .arg(name, QLatin1String(pcb::sideName(ps))));
            return Step::cancelled();
        }

        ctx.selection().clear();
        for (const EntityId id : primary.entities)
            ctx.selection().add(id);

        const Document* other = ctx.link() ? ctx.link()->linkCompanion() : nullptr;
        pcb::NetHit companionHit;
        if (other)
            companionHit = hitOf(*other, primary.name);

        ctx.info(QStringLiteral("XNET '%1' — %2 · %3 object(s) highlighted")
                     .arg(primary.name, QLatin1String(pcb::sideName(ps)))
                     .arg(primary.objects()));
        if (ps == pcb::DocSide::Sheet)
            ctx.info(QStringLiteral("  sheet side: %1 pin(s), %2 wire(s)")
                         .arg(primary.pins)
                         .arg(primary.wires));
        else
            ctx.info(QStringLiteral("  board side: %1 pad(s), %2 copper object(s) — the same "
                                    "counts NETLIST PCB prints for this net")
                         .arg(primary.pads)
                         .arg(primary.copper));

        // The window learns which net is highlighted in EVERY case: without a
        // companion view the net is highlighted on this side only, which is
        // exactly what the message above says — and the canvas needs to know
        // (PCB-A1: the highlighted net is the one whose ratsnest edges stay).
        if (ctx.link())
            ctx.link()->linkNet(primary.name, primary.objects(),
                                other ? companionHit.objects() : 0);

        if (!other) {
            ctx.info(QStringLiteral("  no companion view: the net is highlighted on this side only"));
            return Step::done();
        }
        const pcb::DocSide os = pcb::sideOf(*other);
        if (companionHit.found) {
            ctx.info(QStringLiteral("  companion %1: '%2' → %3 object(s) (%4 pad(s), %5 copper, "
                                    "%6 pin(s), %7 wire(s)) highlighted")
                         .arg(QLatin1String(pcb::sideName(os)), companionHit.name)
                         .arg(companionHit.objects())
                         .arg(companionHit.pads)
                         .arg(companionHit.copper)
                         .arg(companionHit.pins)
                         .arg(companionHit.wires));
        } else {
            ctx.info(QStringLiteral("  companion %1: no net named '%2' — the name is a link gap on "
                                    "this pair (the two drawings name their nets differently)")
                         .arg(QLatin1String(pcb::sideName(os)), primary.name));
        }
        return Step::done();
    }
};

// ------------------------------------------------------------------- XGOTO
class XgotoCommand : public Command {
public:
    const char* name() const override { return "XGOTO"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("XGOTO <ref> — centre both views on that component:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        const QString ref = v.kind == InputValue::Kind::Text ? v.text.trimmed() : QString();
        if (ref.isEmpty()) {
            ctx.info(QStringLiteral("XGOTO: name a designator, e.g. XGOTO C1"));
            return Step::cancelled();
        }
        return run(ctx, ref);
    }

    static Step run(CommandContext& ctx, const QString& ref)
    {
        const std::vector<EntityId> here = pcb::entitiesOfComponent(ctx.doc(), ref);
        const BBox2d hereBox = pcb::boundsOfEntities(ctx.doc(), here);
        const pcb::DocSide ps = pcb::sideOf(ctx.doc());

        const Document* other = ctx.link() ? ctx.link()->linkCompanion() : nullptr;
        std::vector<EntityId> there;
        BBox2d thereBox;
        if (other) {
            there = pcb::entitiesOfComponent(*other, ref);
            thereBox = pcb::boundsOfEntities(*other, there);
        }

        if (here.empty() && there.empty()) {
            ctx.info(QStringLiteral("XGOTO: '%1' is drawn neither on the open %2 nor on the "
                                    "companion — nothing to centre on")
                         .arg(ref, QLatin1String(pcb::sideName(ps))));
            return Step::cancelled();
        }

        const bool centred = ctx.link() ? ctx.link()->linkFocus(ref) : false;
        ctx.info(QStringLiteral("XGOTO '%1' — %2").arg(ref, centred ? QStringLiteral("both views centred")
                                                                   : QStringLiteral("no view to centre")));
        if (!here.empty())
            ctx.info(QStringLiteral("  open %1: %2 entit(ies), centre %3")
                         .arg(QLatin1String(pcb::sideName(ps)))
                         .arg(here.size())
                         .arg(pointText(hereBox.center())));
        else
            ctx.info(QStringLiteral("  open %1: not drawn (link gap)")
                         .arg(QLatin1String(pcb::sideName(ps))));
        if (other) {
            if (!there.empty())
                ctx.info(QStringLiteral("  companion %1: %2 entit(ies), centre %3")
                             .arg(QLatin1String(pcb::sideName(pcb::sideOf(*other))))
                             .arg(there.size())
                             .arg(pointText(thereBox.center())));
            else
                ctx.info(QStringLiteral("  companion %1: not drawn (link gap)")
                             .arg(QLatin1String(pcb::sideName(pcb::sideOf(*other)))));
        }
        return Step::done();
    }
};

std::unique_ptr<Command> makeSelectpcb() { return std::make_unique<SelectpcbCommand>(); }
std::unique_ptr<Command> makeSelectsch() { return std::make_unique<SelectschCommand>(); }
std::unique_ptr<Command> makeReposition() { return std::make_unique<RepositionCommand>(); }
std::unique_ptr<Command> makeArrange() { return std::make_unique<ArrangeCommand>(); }
std::unique_ptr<Command> makeClasspcb() { return std::make_unique<ClasspcbCommand>(); }
std::unique_ptr<Command> makeXlink() { return std::make_unique<XlinkCommand>(); }
std::unique_ptr<Command> makeXselect() { return std::make_unique<XselectCommand>(); }
std::unique_ptr<Command> makeXnet() { return std::make_unique<XnetCommand>(); }
std::unique_ptr<Command> makeXgoto() { return std::make_unique<XgotoCommand>(); }

} // namespace

void registerCrossSelectCommands(CommandProcessor& p)
{
    p.registerCommand(&makeSelectpcb);
    p.registerCommand(&makeSelectsch);
    p.registerCommand(&makeReposition);
    p.registerCommand(&makeArrange);
    p.registerCommand(&makeClasspcb);
    // E5 — the visible link: report it, select across it, light a net on both
    // sides, and centre both views on one component.
    p.registerCommand(&makeXlink);
    p.registerCommand(&makeXselect);
    p.registerCommand(&makeXnet);
    p.registerCommand(&makeXgoto);
}

} // namespace viki
