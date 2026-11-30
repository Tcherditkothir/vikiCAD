#include "CommandProcessor.h"

#include <algorithm>
#include <cmath>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "doc/Entities.h"
#include "io/QueryJson.h"
#include "pcb/LayerTable.h"
#include "pcb/PadStack.h"

// ------------------------------------------------------------- PCBPADSTACK (M9)
//
// The practitioner's reformulation of M9 (verdict of 2026-11-29, t_9fec9cf5) is
// the spec of this command: "the frequent case is not the exotic shape — it is
// THE SAME SHAPES WITH DIFFERENT DIMENSIONS PER LAYER (antipad, thermal relief,
// surface vs plane)". So the verb edits exactly that, on ONE pad, by name:
//
//   PCBPADSTACK <designator>.<pad>              the pad as drawn + its table
//   PCBPADSTACK <pad> JSON                      the same, machine-readable
//   PCBPADSTACK <pad> SIZE <layer>=<w>x<h> …    the copper on those layers
//   PCBPADSTACK <pad> ANTIPAD <layer>=<mm>|NONE the plane clears that gap
//   PCBPADSTACK <pad> THERMAL <layer>=<spoke>x<gap>|NONE  …or connects with
//                                               a thermal relief
//   PCBPADSTACK <pad> RESET [<layer>]           drop the table (or one layer)
//
// `<layer>` is TOP, BOTTOM, MID<n>, INNER (every inner layer) or an Altium
// number 1..32. INNER is Altium's own "mid" size and is what makes a
// top/middle/bottom pad ONE entry instead of thirty identical ones.
//
// WHAT IS REFUSED, AND WHY IT IS NAMED
//   * a layer that is not copper (the stack names copper only);
//   * a layer the BOARD does not carry — a table entry on a MID5 that no layer
//     of this document has would be a measurement nobody could ever see;
//   * the layer the pad is DRAWN on, when the pad is not a through-hole pad:
//     that copper IS the drawing, and an entry contradicting it would make the
//     canvas lie. A pad drawn on 74 (every copper layer) has no such layer, so
//     every copper layer is editable there — which is the through-hole case this
//     card is about;
//   * a dimension that is not a dimension: zero, negative, past 25.4 mm, or a
//     size given without both sides;
//   * a plane connection on a layer where the pad has no copper at all;
//   * ANTIPAD and THERMAL on the same layer: a layer is either cleared or
//     connected, and saying both is a contradiction, not a preference.
//
// Every mutation is ONE transaction (TransactionScope) on ONE entity
// (beginModify/endModify), so a single UNDO takes the whole command back. A
// command that changes nothing commits nothing: an empty Ctrl+Z is a bug.

namespace viki {
namespace {

constexpr double kMaxPadMm = 25.4;     // an inch: past this it is not a pad
constexpr double kMaxPlaneMm = 5.0;    // an air gap larger than this is a typo

QStringList splitWords(const QString& text)
{
    return text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

// One `<key>=<value>` argument. The key is a layer token, the value is what the
// verb says it is.
struct Assign {
    QString key;
    QString value;
};

bool parseAssign(const QString& arg, Assign& out)
{
    const int eq = int(arg.indexOf(QLatin1Char('=')));
    if (eq <= 0 || eq + 1 >= arg.size())
        return false;
    out.key = arg.left(eq).trimmed();
    out.value = arg.mid(eq + 1).trimmed();
    return !out.key.isEmpty() && !out.value.isEmpty();
}

// "<w>x<h>" -> two lengths. Also accepts "<w>*<h>" and "<w>,<h>" so a shell that
// eats an asterisk does not turn a size into a mystery.
bool parseSize(const QString& text, double& w, double& h)
{
    QString t = text;
    t.replace(QLatin1Char('*'), QLatin1Char('x'));
    t.replace(QLatin1Char(','), QLatin1Char('x'));
    const QStringList parts = t.split(QLatin1Char('x'), Qt::SkipEmptyParts);
    if (parts.size() != 2)
        return false;
    bool ok1 = false, ok2 = false;
    w = parts.at(0).toDouble(&ok1);
    h = parts.at(1).toDouble(&ok2);
    return ok1 && ok2;
}

bool parseMm(const QString& text, double& mm)
{
    bool ok = false;
    mm = text.toDouble(&ok);
    return ok;
}

bool isNone(const QString& value)
{
    return value.compare(QLatin1String("NONE"), Qt::CaseInsensitive) == 0
           || value.compare(QLatin1String("CLEAR"), Qt::CaseInsensitive) == 0;
}

QString formatMm(double v) { return QString::number(v, 'f', 4); }

// The copper layers this DOCUMENT carries, as Altium numbers, ascending. A table
// entry on a layer the board does not have is refused by name, not stored.
std::vector<int> boardCopperLayers(const Document& doc)
{
    std::vector<int> out;
    for (int layer = 1; layer <= 32; ++layer)
        if (doc.layerByName(pcb::pcbLayerInfo(layer).name))
            out.push_back(layer);
    return out;
}

QString layerList(const std::vector<int>& layers)
{
    QStringList names;
    for (const int l : layers)
        names << pcb::pcbLayerField(l);
    return names.join(QStringLiteral(", "));
}

// The pad the user named, by `<designator>.<pad>`. Returns kInvalidEntityId when
// the document has none; `error` says which of the two failures it was.
EntityId findPad(const Document& doc, const QString& ref, QString& error)
{
    const int dot = int(ref.lastIndexOf(QLatin1Char('.')));
    if (dot <= 0 || dot + 1 >= ref.size()) {
        error = QStringLiteral("give the pad as <designator>.<pad>, e.g. U1.14");
        return kInvalidEntityId;
    }
    const QString comp = ref.left(dot);
    const QString pad = ref.mid(dot + 1);
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
            continue;
        if (x.value(QStringLiteral("pcb.comp")).toString() == comp
            && x.value(QStringLiteral("pcb.pad")).toString() == pad)
            return id;
    }
    error = QStringLiteral("no pad %1.%2 in the open document").arg(comp, pad);
    return kInvalidEntityId;
}

class PcbpadstackCommand : public Command {
public:
    const char* name() const override { return "PCBPADSTACK"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBPADSTACK <designator>.<pad> [SIZE <layer>=<w>x<h> | "
                                         "ANTIPAD <layer>=<mm>|NONE | THERMAL "
                                         "<layer>=<spoke>x<gap>|NONE | RESET [<layer>] | JSON] "
                                         "<blank = report>:")); 
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        QStringList args;
        if (v.kind == InputValue::Kind::Text)
            args = splitWords(v.text.trimmed());
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();

        if (args.isEmpty()) {
            ctx.info(QStringLiteral("PCBPADSTACK: name a pad as <designator>.<pad>, e.g. U1.14"));
            return Step::cancelled();
        }
        const QString ref = args.takeFirst();
        QString why;
        const EntityId id = findPad(ctx.doc(), ref, why);
        if (id == kInvalidEntityId) {
            ctx.info(QStringLiteral("PCBPADSTACK: %1").arg(why));
            return Step::cancelled();
        }

        const QString verb = args.isEmpty() ? QStringLiteral("REPORT") : args.takeFirst().toUpper();

        if (verb == QLatin1String("JSON")) {
            reportJson(ctx, id);
            return Step::done();
        }
        if (verb == QLatin1String("REPORT")) {
            reportText(ctx, id, ref);
            return Step::done();
        }
        if (verb == QLatin1String("RESET")) {
            if (!reset(ctx, id, args))
                return Step::cancelled();
            return Step::done();
        }
        if (verb != QLatin1String("SIZE") && verb != QLatin1String("ANTIPAD")
            && verb != QLatin1String("THERMAL")) {
            ctx.info(QStringLiteral("PCBPADSTACK: '%1' is not a verb — SIZE, ANTIPAD, THERMAL, "
                                    "RESET, JSON").arg(verb));
            return Step::cancelled();
        }
        if (args.isEmpty()) {
            ctx.info(QStringLiteral("PCBPADSTACK %1: give at least one <layer>=<value>").arg(verb));
            return Step::cancelled();
        }
        return edit(ctx, id, ref, verb, args) ? Step::done() : Step::cancelled();
    }

private:
    // ---------------------------------------------------------------- report
    static bool frameOf(CommandContext& ctx, EntityId id, pcb::PadFrame& frame,
                        pcb::PadStack& stack)
    {
        const Entity* e = ctx.doc().entity(id);
        if (!e)
            return false;
        if (!pcb::padFrame(*e, frame)) {
            ctx.info(QStringLiteral("PCBPADSTACK: this pad's drawing is not a shape this model can "
                                    "read (its outline is neither a circle nor a 4/8/34-vertex "
                                    "polygon) — the table cannot be built on it"));
            return false;
        }
        stack = pcb::padStackOf(*e);
        return true;
    }

    static void reportText(CommandContext& ctx, EntityId id, const QString& ref)
    {
        pcb::PadFrame frame;
        pcb::PadStack stack;
        if (!frameOf(ctx, id, frame, stack))
            return;
        for (const QString& line : pcb::padStackToText(frame, stack, ref).split(QLatin1Char('\n')))
            if (!line.trimmed().isEmpty())
                ctx.info(line);
        if (stack.empty())
            ctx.info(QStringLiteral("  the DRC measures this pad at its drawn size on every layer "
                                    "it touches"));
        else
            ctx.info(QStringLiteral("  %1 layer(s) differ from the drawing; the DRC measures each "
                                    "of them with that layer's copper")
                         .arg(int(stack.layers().size())));
    }

    static void reportJson(CommandContext& ctx, EntityId id)
    {
        pcb::PadFrame frame;
        pcb::PadStack stack;
        if (!frameOf(ctx, id, frame, stack))
            return;
        QJsonObject drawn;
        drawn.insert(QStringLiteral("w"), frame.size.w);
        drawn.insert(QStringLiteral("h"), frame.size.h);
        drawn.insert(QStringLiteral("shape"), pcb::padShapeToken(frame.shape));
        drawn.insert(QStringLiteral("rotationDeg"), frame.rotation * 180.0 / M_PI);
        drawn.insert(QStringLiteral("layer"),
                     pcb::pcbLayerField(frame.altiumLayer).isEmpty()
                         ? QString::number(frame.altiumLayer)
                         : pcb::pcbLayerField(frame.altiumLayer));
        QJsonObject root;
        root.insert(QStringLiteral("drawn"), drawn);
        root.insert(QStringLiteral("stack"), stack.toJson());
        root.insert(QStringLiteral("layers"), int(stack.layers().size()));
        ctx.info(QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
    }

    // ------------------------------------------------------------- resolution
    // One `<layer>=<value>` key to an Altium layer number, with the refusals that
    // belong to the LAYER itself (not to the verb).
    static bool resolveLayer(CommandContext& ctx, const QString& token, int& layer,
                             const std::vector<int>& boardLayers)
    {
        if (token.compare(QLatin1String("INNER"), Qt::CaseInsensitive) == 0) {
            layer = pcb::PadStack::kInnerLayer;
            const bool any = boardLayers.size() > 2;
            if (!any) {
                ctx.info(QStringLiteral("PCBPADSTACK: INNER names the inner copper layers, and this "
                                        "board has none (%1) — name TOP or BOTTOM")
                             .arg(layerList(boardLayers)));
                return false;
            }
            return true;
        }
        const int n = pcb::pcbLayerFromField(token);
        if (n <= 0) {
            ctx.info(QStringLiteral("PCBPADSTACK: '%1' is not a layer — TOP, BOTTOM, MID<n>, INNER or "
                                    "an Altium number 1..32").arg(token));
            return false;
        }
        if (!pcb::isCopperLayer(n)) {
            ctx.info(QStringLiteral("PCBPADSTACK: %1 (%2) is not a copper layer — a pad stack names "
                                    "copper only").arg(pcb::pcbLayerField(n)).arg(n));
            return false;
        }
        if (std::find(boardLayers.begin(), boardLayers.end(), n) == boardLayers.end()) {
            ctx.info(QStringLiteral("PCBPADSTACK: this board carries no copper layer %1 (%2) — it "
                                    "carries %3")
                         .arg(pcb::pcbLayerField(n))
                         .arg(n)
                         .arg(layerList(boardLayers)));
            return false;
        }
        layer = n;
        return true;
    }

    // The pad's copper exists on `layer` when the pad is a through-hole one (74),
    // when the layer is the one it is drawn on, or when the table already says so.
    static bool padHasCopperOn(const pcb::PadFrame& frame, const pcb::PadStack& stack, int layer)
    {
        if (frame.altiumLayer == 74 || frame.altiumLayer == layer)
            return true;
        return stack.entryFor(layer) != nullptr;
    }

    // --------------------------------------------------------------- the edit
    static bool edit(CommandContext& ctx, EntityId id, const QString& ref, const QString& verb,
                     const QStringList& args)
    {
        const Entity* e = ctx.doc().entity(id);
        pcb::PadFrame frame;
        pcb::PadStack stack;
        if (!e || !pcb::padFrame(*e, frame)) {
            ctx.info(QStringLiteral("PCBPADSTACK: this pad's drawing is not a shape this model can "
                                    "read — the table cannot be built on it"));
            return false;
        }
        stack = pcb::padStackOf(*e);
        const std::vector<int> boardLayers = boardCopperLayers(ctx.doc());

        // A SIZE entry on the layer the pad is DRAWN on would contradict the
        // drawing; a through-hole pad (74) has no such layer.
        const QString drawnToken = pcb::pcbLayerField(frame.altiumLayer);

        pcb::PadStack before = stack;
        QStringList done;

        for (const QString& arg : args) {
            Assign a;
            if (!parseAssign(arg, a)) {
                ctx.info(QStringLiteral("PCBPADSTACK %1: '%2' is not <layer>=<value>").arg(verb, arg));
                return false;
            }
            int layer = 0;
            if (!resolveLayer(ctx, a.key, layer, boardLayers))
                return false;

            pcb::PadLayerEntry entry;
            if (const pcb::PadLayerEntry* cur = stack.entry(layer))
                entry = *cur;

            if (verb == QLatin1String("SIZE")) {
                if (layer == frame.altiumLayer && frame.altiumLayer != 74) {
                    ctx.info(QStringLiteral("PCBPADSTACK SIZE: %1 is the layer this pad is DRAWN on "
                                            "— its copper there IS the drawing (%2 x %3 mm). Name "
                                            "another layer, or change the pad itself.")
                                 .arg(drawnToken, formatMm(frame.size.w), formatMm(frame.size.h)));
                    return false;
                }
                double w = 0.0, h = 0.0;
                if (!parseSize(a.value, w, h)) {
                    ctx.info(QStringLiteral("PCBPADSTACK SIZE: '%1' is not <w>x<h> in mm, e.g. "
                                            "SIZE MID2=0.6x0.9").arg(a.value));
                    return false;
                }
                if (w <= 0.0 || h <= 0.0 || w > kMaxPadMm || h > kMaxPadMm) {
                    ctx.info(QStringLiteral("PCBPADSTACK SIZE: %1 x %2 mm is not a dimension — both "
                                            "sides must be > 0 and at most %3 mm")
                                 .arg(formatMm(w))
                                 .arg(formatMm(h))
                                 .arg(formatMm(kMaxPadMm)));
                    return false;
                }
                entry.hasSize = true;
                entry.size = pcb::PadSize{w, h};
                done << QStringLiteral("%1 copper %2 x %3 mm")
                            .arg(layer == pcb::PadStack::kInnerLayer ? QStringLiteral("INNER")
                                                                    : pcb::pcbLayerField(layer))
                            .arg(formatMm(w))
                            .arg(formatMm(h));
            } else if (verb == QLatin1String("ANTIPAD")) {
                if (isNone(a.value)) {
                    entry.hasAntipad = false;
                    entry.antipad = 0.0;
                    done << QStringLiteral("%1 antipad cleared")
                                .arg(layer == pcb::PadStack::kInnerLayer
                                         ? QStringLiteral("INNER")
                                         : pcb::pcbLayerField(layer));
                } else {
                    if (!padHasCopperOn(frame, stack, layer)) {
                        ctx.info(QStringLiteral("PCBPADSTACK ANTIPAD: the pad has no copper on %1 — "
                                                "give `SIZE %1=<w>x<h>` first (or use a "
                                                "through-hole pad)")
                                     .arg(a.key.toUpper()));
                        return false;
                    }
                    if (entry.thermal) {
                        ctx.info(QStringLiteral("PCBPADSTACK ANTIPAD: %1 is CONNECTED with a thermal "
                                                "relief — a layer is either cleared or connected. "
                                                "Clear the thermal first (ANTIPAD/THERMAL <layer>=NONE)")
                                     .arg(a.key.toUpper()));
                        return false;
                    }
                    double mm = 0.0;
                    if (!parseMm(a.value, mm) || mm <= 0.0 || mm > kMaxPlaneMm) {
                        ctx.info(QStringLiteral("PCBPADSTACK ANTIPAD: '%1' is not a gap in mm "
                                                "(0 < gap <= %2)")
                                     .arg(a.value)
                                     .arg(formatMm(kMaxPlaneMm)));
                        return false;
                    }
                    entry.hasAntipad = true;
                    entry.antipad = mm;
                    done << QStringLiteral("%1 antipad %2 mm")
                                .arg(layer == pcb::PadStack::kInnerLayer
                                         ? QStringLiteral("INNER")
                                         : pcb::pcbLayerField(layer))
                                .arg(formatMm(mm));
                }
            } else { // THERMAL
                if (isNone(a.value)) {
                    entry.thermal = false;
                    entry.spoke = 0.0;
                    entry.gap = 0.0;
                    done << QStringLiteral("%1 thermal cleared")
                                .arg(layer == pcb::PadStack::kInnerLayer
                                         ? QStringLiteral("INNER")
                                         : pcb::pcbLayerField(layer));
                } else {
                    if (!padHasCopperOn(frame, stack, layer)) {
                        ctx.info(QStringLiteral("PCBPADSTACK THERMAL: the pad has no copper on %1 — "
                                                "give `SIZE %1=<w>x<h>` first (or use a "
                                                "through-hole pad)")
                                     .arg(a.key.toUpper()));
                        return false;
                    }
                    if (entry.hasAntipad) {
                        ctx.info(QStringLiteral("PCBPADSTACK THERMAL: %1 is CLEARED by an antipad — a "
                                                "layer is either cleared or connected. Clear the "
                                                "antipad first (ANTIPAD/THERMAL <layer>=NONE)")
                                     .arg(a.key.toUpper()));
                        return false;
                    }
                    double spoke = 0.0, gap = 0.0;
                    if (!parseSize(a.value, spoke, gap) || spoke <= 0.0 || gap <= 0.0
                        || spoke > kMaxPlaneMm || gap > kMaxPlaneMm) {
                        ctx.info(QStringLiteral("PCBPADSTACK THERMAL: '%1' is not "
                                                "<spoke>x<gap> in mm (both in 0..%2), e.g. "
                                                "THERMAL MID2=0.5x0.3")
                                     .arg(a.value)
                                     .arg(formatMm(kMaxPlaneMm)));
                        return false;
                    }
                    entry.thermal = true;
                    entry.spoke = spoke;
                    entry.gap = gap;
                    done << QStringLiteral("%1 thermal spoke %2 mm, gap %3 mm")
                                .arg(layer == pcb::PadStack::kInnerLayer
                                         ? QStringLiteral("INNER")
                                         : pcb::pcbLayerField(layer))
                                .arg(formatMm(spoke))
                                .arg(formatMm(gap));
                }
            }
            stack.setEntry(layer, entry);
        }

        if (stack.toJson() == before.toJson()) {
            ctx.info(QStringLiteral("PCBPADSTACK %1: nothing changed — %2 already says that, so no "
                                    "undo step was recorded")
                         .arg(ref, verb));
            return true;
        }

        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBPADSTACK %1 %2").arg(ref, verb));
            Entity* live = ctx.doc().beginModify(id);
            if (!live) {
                ctx.info(QStringLiteral("PCBPADSTACK: the pad vanished while it was being edited"));
                return false;
            }
            pcb::setPadStack(*live, stack);
            ctx.doc().endModify(id);
            tx.commit();
        }

        ctx.info(QStringLiteral("PCBPADSTACK %1: %2").arg(ref, done.join(QStringLiteral(" · "))));
        if (stack.empty())
            ctx.info(QStringLiteral("  the table is EMPTY: the pad is mono-dimensional again, and the "
                                    "DRC measures it at its drawn size everywhere"));
        else
            ctx.info(QStringLiteral("  %1 layer(s) differ from the drawing · document digest %2")
                         .arg(int(stack.layers().size()))
                         .arg(queryjson::documentDigest(ctx.doc()).left(16)));
        ctx.info(QStringLiteral("  one UNDO takes this command back (one transaction, one entity)"));
        return true;
    }

    static bool reset(CommandContext& ctx, EntityId id, const QStringList& args)
    {
        const Entity* e = ctx.doc().entity(id);
        if (!e)
            return false;
        pcb::PadStack stack = pcb::padStackOf(*e);
        const pcb::PadStack before = stack;
        if (stack.empty()) {
            ctx.info(QStringLiteral("PCBPADSTACK RESET: this pad carries no per-layer table — nothing "
                                    "to reset"));
            return true;
        }
        if (args.isEmpty()) {
            stack.clear();
        } else {
            const std::vector<int> boardLayers = boardCopperLayers(ctx.doc());
            for (const QString& token : args) {
                int layer = 0;
                if (!resolveLayer(ctx, token, layer, boardLayers))
                    return false;
                if (!stack.hasEntry(layer)) {
                    ctx.info(QStringLiteral("PCBPADSTACK RESET: %1 is not in this pad's table")
                                 .arg(token.toUpper()));
                    continue;
                }
                stack.removeEntry(layer);
            }
        }
        if (stack.toJson() == before.toJson()) {
            ctx.info(QStringLiteral("PCBPADSTACK RESET: nothing changed — no undo step was recorded"));
            return true;
        }
        {
            TransactionScope tx(ctx.doc(), QStringLiteral("PCBPADSTACK RESET"));
            Entity* live = ctx.doc().beginModify(id);
            if (!live) {
                ctx.info(QStringLiteral("PCBPADSTACK RESET: the pad vanished while it was being edited"));
                return false;
            }
            pcb::setPadStack(*live, stack);
            ctx.doc().endModify(id);
            tx.commit();
        }
        ctx.info(QStringLiteral("PCBPADSTACK RESET: %1 — %2")
                     .arg(stack.empty() ? QStringLiteral("the pad is mono-dimensional again")
                                        : QStringLiteral("%1 layer(s) left in the table")
                                              .arg(int(stack.layers().size())),
                          QStringLiteral("one UNDO takes it back")));
        return true;
    }
};

} // namespace

std::unique_ptr<Command> makePcbpadstack() { return std::make_unique<PcbpadstackCommand>(); }

void registerPcbPadStackCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbpadstack);
}

} // namespace viki
