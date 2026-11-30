#include "CommandProcessor.h"

#include <algorithm>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "pcb/Inspect.h"
#include "render/HitTest.h"

// E2 — selection and inspection of a BOARD, from the one command processor.
//
// The canvas click, the Properties dock and these two commands must not be
// three opinions: the priority rule lives in hittest::pickStack, the fields in
// pcb::inspectObject/inspectNet/inspectComponent, and both front ends call them.
// That is what makes a headless proof of a mouse gesture meaningful.
//
//   PCBPICK [ADD|TOGGLE] <point>   pick at a world point with the CAM priority
//                                 (top-of-stack layer first, see render/HitTest.h);
//                                 the default REPLACES the selection, ADD extends it
//                                 (the Shift+click twin). Reports the full stack —
//                                 every candidate with its layer rank and distance —
//                                 so "why this object" is answered, not implied.
//   PCBINSPECT SELECTED           the selection: one object in full, or N objects
//                                 summarised (with a net/component roll-up)
//   PCBINSPECT OBJECT <id>        one object's raw fields
//   PCBINSPECT NET <name>         a net: its pads, its copper counts, its members
//   PCBINSPECT COMPONENT <ref>    a designator: footprint, layer, pads, nets
//   PCBINDEX [NET <name>|COMPONENT <ref>]
//                                 the LIVE connectivity index (pcb/NetIndex.h):
//                                 nets -> objects/pads/components and back, with
//                                 a digest, and the cost of the update that got
//                                 it there. There is deliberately NO "reindex"
//                                 verb: asking the question is what keeps it
//                                 live (M10's whole point).
//
// Read-only: nothing here mutates the document or the selection (except
// PCBPICK, whose whole job is the selection).
namespace viki {
namespace {

QString jsonLine(const QJsonObject& o)
{
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

class PcbPickCommand : public Command {
public:
    const char* name() const override { return "PCBPICK"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("Pick mode [Replace/Add/Toggle] <Replace>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_st) {
        case St::Mode: {
            if (v.kind == InputValue::Kind::Finish) {
                m_mode = Mode::Replace; // Enter / a click on the canvas
            } else if (v.kind == InputValue::Kind::Keyword ||
                       v.kind == InputValue::Kind::Text) {
                const QString m = v.text.trimmed().toUpper();
                // A script usually opens with the point: "PCBPICK 12.5,40".
                // The processor hands that token to this Keyword stage verbatim,
                // so it is parsed here as the point it is — a bare coordinate is
                // never mistaken for a mode.
                if (m.contains(QLatin1Char(','))) {
                    if (const auto p = parsePointToken(v.text.trimmed(), Vec2d{0, 0},
                                                       ctx.unitFactor()))
                        return pick(ctx, *p);
                    ctx.info(QStringLiteral("PCBPICK: '%1' is not a point (expected x,y)")
                                 .arg(v.text));
                    return Step::cancelled();
                }
                if (m.startsWith(QLatin1String("A")))
                    m_mode = Mode::Add;
                else if (m.startsWith(QLatin1String("T")))
                    m_mode = Mode::Toggle;
                else
                    m_mode = Mode::Replace;
            } else {
                return Step::cancelled();
            }
            m_st = St::Point;
            return Step::cont(InputKind::Point, QStringLiteral("Pick point:"));
        }
        case St::Point: {
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            return pick(ctx, v.point);
        }
        }
        return Step::cancelled();
    }

private:
    enum class St { Mode, Point };
    enum class Mode { Replace, Add, Toggle };

    Step pick(CommandContext& ctx, const Vec2d& p)
    {
        const double tol = std::max(ctx.pickTolerance(), 1e-4);
        const std::vector<hittest::PickHit> stack = hittest::pickStack(ctx.doc(), p, tol);
        ctx.info(QStringLiteral("pick at (%1, %2) — tolerance %3 mm · %4 candidate(s)")
                     .arg(p.x, 0, 'f', 4)
                     .arg(p.y, 0, 'f', 4)
                     .arg(tol, 0, 'f', 4)
                     .arg(stack.size()));
        // The headless twin of a click must be REACHABLE the way a click is: a
        // masked object (M4) and a locked layer are visible but out of reach, so
        // the click lands on the next candidate down the stack — exactly what the
        // canvas does (CanvasWidget::topPickable). The PCBVIS object-family filter
        // is a VIEW state the canvas owns; it is deliberately not assumed here.
        EntityId chosen = kInvalidEntityId;
        int rank = 0;
        for (const hittest::PickHit& h : stack) {
            ++rank;
            const pcb::ObjectInfo o = pcb::inspectObject(ctx.doc(), h.id);
            const Entity* e = ctx.doc().entity(h.id);
            const Layer* layer = e ? ctx.doc().layer(e->layerId()) : nullptr;
            const bool locked = layer && layer->locked;
            const bool masked = ctx.mask().masked(h.id);
            const bool reachable = !locked && !masked;
            if (reachable && chosen == kInvalidEntityId)
                chosen = h.id;
            ctx.info(QStringLiteral("  #%1%2 id %3 %4 · rank %5 · %6mm%7%8")
                         .arg(rank)
                         .arg(chosen == h.id ? QStringLiteral(" ←") : QString())
                         .arg(h.id)
                         .arg(o.summary())
                         .arg(h.layerRank)
                         .arg(h.distance, 0, 'f', 4)
                         .arg(masked ? QStringLiteral(" · masked (non-editable)")
                                     : QString())
                         .arg(locked ? QStringLiteral(" · locked layer") : QString()));
            if (rank >= 8) {
                if (stack.size() > size_t(rank))
                    ctx.info(QStringLiteral("  … %1 more").arg(stack.size() - size_t(rank)));
                break;
            }
        }
        if (chosen == kInvalidEntityId) {
            if (m_mode == Mode::Replace)
                ctx.selection().clear();
            ctx.info(QStringLiteral("nothing REACHABLE within %1 mm of that point (%2 hit(s), "
                                    "masked or locked) — selection %3 object(s)")
                         .arg(tol, 0, 'f', 4)
                         .arg(stack.size())
                         .arg(ctx.selection().size()));
            return Step::done();
        }
        if (m_mode == Mode::Replace)
            ctx.selection().clear();
        if (m_mode == Mode::Toggle)
            ctx.selection().toggle(chosen);
        else
            ctx.selection().add(chosen);
        ctx.info(QStringLiteral("selected id %1 — %2 · selection %3 object(s)")
                     .arg(chosen)
                     .arg(pcb::inspectObject(ctx.doc(), chosen).summary())
                     .arg(ctx.selection().size()));
        return Step::done();
    }

    St m_st = St::Mode;
    Mode m_mode = Mode::Replace;
};

class PcbInspectCommand : public Command {
public:
    const char* name() const override { return "PCBINSPECT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Keyword,
            QStringLiteral("Inspect [Selected/Object/Net/Component] <Selected>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_st) {
        case St::What: {
            if (v.kind == InputValue::Kind::Finish)
                return selected(ctx);
            if (v.kind != InputValue::Kind::Keyword && v.kind != InputValue::Kind::Text) {
                ctx.info(QStringLiteral("PCBINSPECT: expected Selected, Object, Net or "
                                        "Component"));
                return Step::cancelled();
            }
            const QString what = v.text.trimmed().toUpper();
            if (what.startsWith(QLatin1String("O"))) {
                m_st = St::ObjectId;
                return Step::cont(InputKind::Number, QStringLiteral("Object id:"));
            }
            if (what.startsWith(QLatin1String("N"))) {
                m_st = St::NetName;
                return Step::cont(InputKind::Text, QStringLiteral("Net name:"));
            }
            if (what.startsWith(QLatin1String("C"))) {
                m_st = St::CompRef;
                return Step::cont(InputKind::Text, QStringLiteral("Component designator:"));
            }
            return selected(ctx);
        }
        case St::ObjectId: {
            if (v.kind != InputValue::Kind::Number)
                return Step::cancelled();
            const pcb::ObjectInfo o =
                pcb::inspectObject(ctx.doc(), EntityId(std::llround(v.number)));
            for (const QString& line : pcb::inspectToText(o))
                ctx.info(line);
            if (!o.valid)
                return Step::cancelled();
            if (!o.net.isEmpty()) {
                const pcb::NetInfo n = pcb::inspectNet(ctx.doc(), o.net);
                ctx.info(QStringLiteral("  net         %1 — %2").arg(n.name, n.summary()));
            }
            if (!o.component.isEmpty()) {
                const pcb::ComponentInfo c = pcb::inspectComponent(ctx.doc(), o.component);
                ctx.info(QStringLiteral("  component   %1 · footprint %2 · %3")
                             .arg(c.designator,
                                  c.footprint.isEmpty() ? QStringLiteral("unknown")
                                                        : c.footprint,
                                  c.layer.isEmpty() ? QStringLiteral("—") : c.layer));
            }
            ctx.info(jsonLine(pcb::inspectToJson(o)));
            return Step::done();
        }
        case St::NetName: {
            if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Keyword)
                return Step::cancelled();
            const pcb::NetInfo n = pcb::inspectNet(ctx.doc(), v.text.trimmed());
            for (const QString& line : pcb::inspectToText(n))
                ctx.info(line);
            if (!n.valid) {
                ctx.info(QStringLiteral("known nets: %1")
                             .arg(pcb::netNames(ctx.doc()).join(QLatin1String(", "))));
                return Step::cancelled();
            }
            ctx.info(jsonLine(pcb::inspectToJson(n)));
            return Step::done();
        }
        case St::CompRef: {
            if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Keyword)
                return Step::cancelled();
            const pcb::ComponentInfo c = pcb::inspectComponent(ctx.doc(), v.text.trimmed());
            for (const QString& line : pcb::inspectToText(c))
                ctx.info(line);
            if (!c.valid) {
                ctx.info(QStringLiteral("known components: %1")
                             .arg(pcb::componentDesignators(ctx.doc())
                                      .join(QLatin1String(", "))));
                return Step::cancelled();
            }
            ctx.info(jsonLine(pcb::inspectToJson(c)));
            return Step::done();
        }
        }
        return Step::cancelled();
    }

private:
    enum class St { What, ObjectId, NetName, CompRef };

    static Step selected(CommandContext& ctx)
    {
        const std::vector<EntityId>& ids = ctx.selection().ids();
        if (ids.empty()) {
            ctx.info(QStringLiteral("PCBINSPECT: the selection is empty — click an object "
                                    "(PCBPICK <point>) or QUERY SELECT <expr> first"));
            return Step::cancelled();
        }
        if (ids.size() == 1) {
            const pcb::ObjectInfo o = pcb::inspectObject(ctx.doc(), ids.front());
            for (const QString& line : pcb::inspectToText(o))
                ctx.info(line);
            if (!o.net.isEmpty()) {
                const pcb::NetInfo n = pcb::inspectNet(ctx.doc(), o.net);
                ctx.info(QStringLiteral("  net         %1 — %2").arg(n.name, n.summary()));
            }
            if (!o.component.isEmpty()) {
                const pcb::ComponentInfo c = pcb::inspectComponent(ctx.doc(), o.component);
                ctx.info(QStringLiteral("  component   %1 · footprint %2 · %3")
                             .arg(c.designator,
                                  c.footprint.isEmpty() ? QStringLiteral("unknown")
                                                        : c.footprint,
                                  c.layer.isEmpty() ? QStringLiteral("—") : c.layer));
            }
            ctx.info(jsonLine(pcb::inspectToJson(o)));
            return Step::done();
        }

        // A GROUP: one line per object (capped), then the roll-up a multi-
        // selection is actually asking for — which layers, which nets, which
        // components, which families.
        ctx.info(QStringLiteral("selection: %1 object(s)").arg(ids.size()));
        QStringList layers, nets, comps, roles;
        const size_t cap = std::min<size_t>(ids.size(), 20);
        for (size_t i = 0; i < cap; ++i) {
            const pcb::ObjectInfo o = pcb::inspectObject(ctx.doc(), ids[i]);
            ctx.info(QStringLiteral("  id %1 %2").arg(o.id).arg(o.summary()));
            if (!o.layerName.isEmpty() && !layers.contains(o.layerName))
                layers << o.layerName;
            if (!o.net.isEmpty() && !nets.contains(o.net))
                nets << o.net;
            if (!o.component.isEmpty() && !comps.contains(o.component))
                comps << o.component;
            if (!o.role.isEmpty() && !roles.contains(o.role))
                roles << o.role;
        }
        if (ids.size() > cap)
            ctx.info(QStringLiteral("  … %1 more object(s)").arg(ids.size() - cap));
        ctx.info(QStringLiteral("  layers      %1").arg(layers.join(QLatin1String(", "))));
        ctx.info(QStringLiteral("  roles       %1").arg(roles.join(QLatin1String(", "))));
        ctx.info(QStringLiteral("  nets        %1").arg(nets.join(QLatin1String(", "))));
        ctx.info(QStringLiteral("  components  %1").arg(comps.join(QLatin1String(", "))));
        return Step::done();
    }

    St m_st = St::What;
};

// ------------------------------------------------------------------ PCBINDEX
//
// M10 — the tree, answered from the index rather than recomputed per question.
// The command is thin ON PURPOSE: the same `pcb::NetIndex` object the Nets panel
// renders is the one that answers here (CommandContext::netIndex()), so a
// headless proof of "the tree is right" is a proof about the window's tree too.
class PcbIndexCommand : public Command {
public:
    const char* name() const override { return "PCBINDEX"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Text,
                          QStringLiteral("PCBINDEX [Net <name>|Component <ref>] [blank = the "
                                         "whole index]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind != InputValue::Kind::Text && v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        const QString text = v.kind == InputValue::Kind::Text ? v.text.trimmed() : QString();

        pcb::NetIndex& index = ctx.netIndex();
        // THE ONLY UPDATE POINT: no command rebuilds on demand, so what the
        // answer costs is what a mutation really costs.
        const bool patched = index.sync(ctx.doc());

        QStringList words = text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (!words.isEmpty()) {
            const QString what = words.first().toUpper();
            const QString arg = words.mid(1).join(QLatin1Char(' ')).trimmed();
            if (what.startsWith(QLatin1String("N"))) {
                const pcb::NetIndexEntry* e = index.net(arg);
                if (!e) {
                    ctx.info(QStringLiteral("PCBINDEX: no net named '%1' — known nets: %2")
                                 .arg(arg, index.netNames().join(QLatin1String(", "))));
                    return Step::cancelled();
                }
                ctx.info(QStringLiteral("net %1 — %2 pad(s) · %3 copper object(s) "
                                        "(t%4 a%5 v%6 f%7 r%8)")
                             .arg(e->name).arg(e->pads).arg(e->copper())
                             .arg(e->tracks).arg(e->arcs).arg(e->vias).arg(e->fills)
                             .arg(e->regions));
                ctx.info(QStringLiteral("  pads        %1")
                             .arg(e->padRefs.isEmpty() ? QStringLiteral("—")
                                                       : e->padRefs.join(QLatin1Char(' '))));
                ctx.info(QStringLiteral("  components  %1")
                             .arg(e->components.isEmpty()
                                      ? QStringLiteral("—")
                                      : e->components.join(QLatin1String(", "))));
                ctx.info(QStringLiteral("  objects     %1 on the net").arg(e->objects.size()));
                const size_t cap = std::min<size_t>(e->objects.size(), 12);
                for (size_t i = 0; i < cap; ++i) {
                    const pcb::NetObjectRef& o = e->objects[i];
                    ctx.info(QStringLiteral("    id %1 %2%3%4")
                                 .arg(o.id)
                                 .arg(o.role.isEmpty() ? QStringLiteral("?") : o.role)
                                 .arg(o.layer.isEmpty() ? QString()
                                                        : QLatin1Char(' ') + o.layer)
                                 .arg(o.component.isEmpty()
                                          ? QString()
                                          : QStringLiteral(" %1.%2")
                                                .arg(o.component, o.pad)));
                }
                if (e->objects.size() > cap)
                    ctx.info(QStringLiteral("    … %1 more object(s)")
                                 .arg(int(e->objects.size() - cap)));
                QJsonArray ids;
                for (const pcb::NetObjectRef& o : e->objects)
                    ids.append(qint64(o.id));
                ctx.info(jsonLine(QJsonObject{
                    {QStringLiteral("net"), e->name},
                    {QStringLiteral("pads"), e->pads},
                    {QStringLiteral("copper"), e->copper()},
                    {QStringLiteral("padRefs"), QJsonArray::fromStringList(e->padRefs)},
                    {QStringLiteral("components"), QJsonArray::fromStringList(e->components)},
                    {QStringLiteral("ids"), ids},
                }));
                return Step::done();
            }
            if (what.startsWith(QLatin1String("C"))) {
                const pcb::ComponentIndexEntry* c = index.component(arg);
                if (!c) {
                    ctx.info(QStringLiteral("PCBINDEX: no component '%1' — known: %2")
                                 .arg(arg, index.componentDesignators().join(QLatin1String(", "))));
                    return Step::cancelled();
                }
                ctx.info(QStringLiteral("component %1 — %2 pad(s) · %3 net(s)")
                             .arg(c->designator).arg(c->pads.size()).arg(c->nets.size()));
                ctx.info(QStringLiteral("  pads        %1")
                             .arg(c->pads.isEmpty() ? QStringLiteral("—")
                                                    : c->pads.join(QLatin1Char(' '))));
                ctx.info(QStringLiteral("  nets        %1")
                             .arg(c->nets.isEmpty() ? QStringLiteral("—")
                                                    : c->nets.join(QLatin1String(", "))));
                ctx.info(QStringLiteral("  objects     %1 tagged entit(ies)").arg(c->ids.size()));
                QJsonArray ids;
                for (const EntityId id : c->ids)
                    ids.append(qint64(id));
                ctx.info(jsonLine(QJsonObject{
                    {QStringLiteral("component"), c->designator},
                    {QStringLiteral("pads"), QJsonArray::fromStringList(c->pads)},
                    {QStringLiteral("nets"), QJsonArray::fromStringList(c->nets)},
                    {QStringLiteral("ids"), ids},
                }));
                return Step::done();
            }
        }

        // The whole index: the counters NETLIST PCB reports, the tree's size, the
        // digest a harness compares, and the cost of the update that produced it.
        ctx.info(QStringLiteral("PCBINDEX: %1 net(s) · %2 component(s) · %3 tagged "
                                "entit(ies)")
                     .arg(index.nets().size())
                     .arg(index.components().size())
                     .arg(index.entities));
        ctx.info(QStringLiteral("  pads        %1 (%2 without a net)")
                     .arg(index.pads)
                     .arg(index.padsWithoutNet));
        ctx.info(QStringLiteral("  copper      %1 object(s) (%2 without a net)")
                     .arg(index.copperObjects)
                     .arg(index.copperWithoutNet));
        // The LAST UPDATE that moved something (a no-op call would print `0 us`
        // and hide the number the card asks for), then this call's own cost.
        ctx.info(QStringLiteral("  live        %1 at revision %2 — %3 us for %4 entit(ies)")
                     .arg(index.lastUpdateRescan
                              ? QStringLiteral("rebuilt (the journal could not answer)")
                              : QStringLiteral("patched (no rescan)"))
                     .arg(qlonglong(index.revision()))
                     .arg(qlonglong(index.lastUpdateMicros))
                     .arg(index.lastUpdateTouched));
        ctx.info(QStringLiteral("  call        %1 us%2")
                     .arg(qlonglong(index.lastSyncMicros))
                     .arg(patched ? QStringLiteral(" (no work: the document did not move)")
                                  : QStringLiteral("")));
        ctx.info(QStringLiteral("  rebuild     %1 us (a full build of this board)")
                     .arg(qlonglong(index.lastRebuildMicros)));
        ctx.info(QStringLiteral("  digest      %1").arg(index.digest()));
        const QJsonObject json = index.toJson();
        ctx.info(jsonLine(QJsonObject{
            {QStringLiteral("nets"), int(index.nets().size())},
            {QStringLiteral("components"), int(index.components().size())},
            {QStringLiteral("entities"), index.entities},
            {QStringLiteral("pads"), index.pads},
            {QStringLiteral("padsWithoutNet"), index.padsWithoutNet},
            {QStringLiteral("copperObjects"), index.copperObjects},
            {QStringLiteral("copperWithoutNet"), index.copperWithoutNet},
            {QStringLiteral("digest"), index.digest()},
            {QStringLiteral("live"), json.value(QStringLiteral("live"))},
        }));
        return Step::done();
    }
};

} // namespace

void registerPcbInspectCommands(CommandProcessor& p)
{
    p.registerCommand([] { return std::unique_ptr<Command>(new PcbPickCommand()); });
    p.registerCommand([] { return std::unique_ptr<Command>(new PcbInspectCommand()); });
    p.registerCommand([] { return std::unique_ptr<Command>(new PcbIndexCommand()); });
}

} // namespace viki
