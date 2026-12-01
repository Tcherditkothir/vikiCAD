#include <algorithm>
#include <cmath>

#include "CommandProcessor.h"
#include "doc/EntitiesEx.h"
#include "geom/GeomUtil.h"
#include "pcb/Drag.h"
#include "pcb/Drc.h"
#include "pcb/Route.h"

// PCB-A3 — the DRAG gesture, proved without a mouse.
//
//   PCBDRAG PICK <x,y> [STRETCH]
//   PCBDRAG COMPONENT <ref> <fromX,fromY> <toX,toY> [GRID <mm>] [NODRC]
//   PCBDRAG SEGMENT <fromX,fromY> <toX,toY> [GRID <mm>] [NODRC]
//   PCBDRAG END <fromX,fromY> <toX,toY> [GRID <mm>] [NODRC]
//
// This is the headless face of the three mouse gestures the canvas grew in the
// same card (gui/canvas/CanvasWidget.cpp: mousePressEvent → m_drag): both call
// pcb/Drag.h, so a gesture replayed here is the gesture a hand makes, and a proof
// never touches the document behind the canvas's back.
//
// PICK says what a press at a point would grab, in the same words the canvas
// publishes through `query ui` — that is how a harness checks its target before
// it drags it (a press on a pad whose centre is 6 px from nothing is not a grab).
//
// PCB-20 — PICK STRETCH is the same question asked by the Shift+press: "the track
// END under the pointer, whatever pad or pour covers it". Without it, a press on a
// pad that a track terminates in answers the PART (that is the CLICK's rule and it
// is what lights a pad's net), and the report NAMES the end it set aside so the
// hand learns the gesture where it matters.
//
// GRID <mm> snaps the DELTA (the translation), which is what the canvas does when
// the grid snap toggle is on: the part keeps its sub-grid offset and moves by
// whole grid steps.
//
// NODRC skips the design-rule comparison. By default the command runs PCBDRC
// before and after the drag and NAMES every violation the move introduced — a
// gesture that quietly creates a short is the one failure a board editor must
// not have.
//
// The whole drag is ONE transaction: one UNDO puts the board back, whatever the
// number of entities it carried (measured on S5M0PCBA1, docs/DEVLOG.md).

namespace viki {
namespace {

class PcbdragCommand : public Command {
public:
    const char* name() const override { return "PCBDRAG"; }

    Step start(CommandContext&) override
    {
        return Step::cont(
            InputKind::Text,
            QStringLiteral("PCBDRAG PICK <x,y> [STRETCH] | COMPONENT <ref> <from> <to> | SEGMENT "
                           "<from> <to> | END <from> <to>  [GRID <mm>] [NODRC]:"));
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
            ctx.info(QStringLiteral("PCBDRAG: state the gesture — PICK, COMPONENT, SEGMENT or "
                                    "END (blank is a click, not a drag)"));
            return Step::cancelled();
        }
        const QString verb = words.takeFirst().toUpper();

        // Modifiers, pulled from the tail wherever they sit.
        bool nodrc = false;
        double grid = 0.0;
        for (int i = words.size() - 1; i >= 0; --i) {
            const QString w = words.at(i).toUpper();
            if (w == QLatin1String("NODRC")) {
                nodrc = true;
                words.removeAt(i);
                continue;
            }
            if (w == QLatin1String("GRID") && i + 1 < words.size()) {
                bool ok = false;
                const double mm = words.at(i + 1).toDouble(&ok);
                if (!ok || mm <= 0.0) {
                    ctx.info(QStringLiteral("PCBDRAG: GRID wants a spacing in mm (got '%1')")
                                 .arg(words.at(i + 1)));
                    return Step::cancelled();
                }
                grid = mm;
                words.removeAt(i + 1);
                words.removeAt(i);
            }
        }

        const double tol = std::max(ctx.pickTolerance(), 1e-3);
        if (verb == QLatin1String("PICK")) {
            // PCB-20 — `PICK <x,y> [STRETCH]`: the same two answers the canvas gives
            // a plain press and a Shift+press. STRETCH is the headless twin of the
            // modifier, so "the gesture is armable here" is a thing a script can ask
            // instead of a thing a hand has to try.
            pcb::DragIntent intent = pcb::DragIntent::Select;
            for (int i = words.size() - 1; i >= 0; --i) {
                const QString w = words.at(i).toUpper();
                if (w == QLatin1String("STRETCH")) {
                    intent = pcb::DragIntent::StretchEnd;
                    words.removeAt(i);
                } else if (w == QLatin1String("SELECT")) {
                    intent = pcb::DragIntent::Select;
                    words.removeAt(i);
                }
            }
            if (words.size() != 1) {
                ctx.info(QStringLiteral("PCBDRAG PICK: one point, <x,y> [STRETCH]"));
                return Step::cancelled();
            }
            const auto p = parsePointToken(words.at(0), ctx.lastPoint(), ctx.unitFactor());
            if (!p) {
                ctx.info(QStringLiteral("PCBDRAG PICK: '%1' is not a point").arg(words.at(0)));
                return Step::cancelled();
            }
            reportTarget(ctx, *p, tol, intent);
            return Step::done();
        }

        pcb::DragPlan plan;
        if (verb == QLatin1String("COMPONENT")) {
            if (words.size() != 3) {
                ctx.info(QStringLiteral("PCBDRAG COMPONENT: <ref> <from x,y> <to x,y>"));
                return Step::cancelled();
            }
            const auto from = parsePointToken(words.at(1), ctx.lastPoint(), ctx.unitFactor());
            const auto to = parsePointToken(words.at(2), ctx.lastPoint(), ctx.unitFactor());
            if (!from || !to) {
                ctx.info(QStringLiteral("PCBDRAG COMPONENT: the two points must be <x,y>"));
                return Step::cancelled();
            }
            plan = pcb::planComponentDrag(ctx.doc(), words.at(0), *from, *to);
            plan.object = words.at(0);
            if (plan.ok) {
                // Masked objects are out of editing reach (M4) — and a part is a
                // SET, so one masked pad refuses the whole part.
                const std::vector<pcb::BoardComponent> comps = pcb::boardComponents(ctx.doc());
                if (const pcb::BoardComponent* c = pcb::findComponent(comps, words.at(0))) {
                    for (const EntityId id : c->entities) {
                        if (!ctx.mask().editable(id)) {
                            plan.ok = false;
                            plan.error = QStringLiteral("refused: '%1' is masked and therefore "
                                                        "non-editable (QUERY UNMASK lifts it)")
                                             .arg(words.at(0));
                            break;
                        }
                    }
                }
            }
        } else if (verb == QLatin1String("SEGMENT") || verb == QLatin1String("END")) {
            if (words.size() != 2) {
                ctx.info(QStringLiteral("PCBDRAG %1: <from x,y> <to x,y>").arg(verb));
                return Step::cancelled();
            }
            const auto from = parsePointToken(words.at(0), ctx.lastPoint(), ctx.unitFactor());
            const auto to = parsePointToken(words.at(1), ctx.lastPoint(), ctx.unitFactor());
            if (!from || !to) {
                ctx.info(QStringLiteral("PCBDRAG %1: the two points must be <x,y>").arg(verb));
                return Step::cancelled();
            }
            // The object a PRESS at `from` would grab — the very function the canvas
            // arms its gesture with (pcb::dragTargetAt). It used to be copperAt,
            // whose priority is the ROUTER's (a pad beats a track), so the command
            // could not name a track end the mouse drags every day: measured on
            // S5M0PCBA1, `PCBDRAG END 134.100,30.100` answered "no track under"
            // while the same press in the window arms an ENDPOINT drag. One press,
            // one answer, both faces.
            const pcb::DragKind want =
                verb == QLatin1String("SEGMENT") ? pcb::DragKind::Segment : pcb::DragKind::Endpoint;
            // PCB-20 — `END` IS the statement "I mean the track end", so it asks the
            // same question the Shift+press asks: the end under the point, whatever
            // pad covers it. Without this the command and the modifier disagreed on
            // exactly the pads the issue is about (measured: 148 of 429 net-carrying
            // ends were answered "a pad covers the copper there"). SEGMENT keeps the
            // click's answer: a body press is already unambiguous.
            const pcb::DragIntent intent = want == pcb::DragKind::Endpoint
                                               ? pcb::DragIntent::StretchEnd
                                               : pcb::DragIntent::Select;
            const pcb::DragTarget target = pcb::dragTargetAt(ctx.doc(), *from, tol, intent);
            if (target.kind != want) {
                QString why;
                if (target.kind == pcb::DragKind::Component) {
                    why = QStringLiteral(" %1 — a pad covers the copper there: press on the track "
                                         "itself, or PCBDRAG COMPONENT the part")
                              .arg(target.ref);
                } else if (!target.refusal.isEmpty()) {
                    why = QStringLiteral(": %1").arg(target.refusal);
                } else {
                    why = want == pcb::DragKind::Endpoint
                              ? QStringLiteral("as a whole segment — press within the pick "
                                               "tolerance of one of its ends for PCBDRAG END")
                              : QStringLiteral("as an end — press on the body of the segment for "
                                               "PCBDRAG SEGMENT");
                }
                ctx.info(QStringLiteral("PCBDRAG %1: that press grabs %2%3")
                             .arg(verb, QLatin1String(pcb::dragKindName(target.kind)), why));
                return Step::cancelled();
            }
            const EntityId track = target.id;
            if (!ctx.mask().editable(track)) {
                ctx.info(QStringLiteral("PCBDRAG %1: that track is masked and therefore "
                                        "non-editable (QUERY UNMASK lifts it)")
                             .arg(verb));
                return Step::cancelled();
            }
            plan = verb == QLatin1String("SEGMENT")
                       ? pcb::planSegmentDrag(ctx.doc(), track, *from, *to, tol)
                       : pcb::planEndpointDrag(ctx.doc(), track, *from, *to, tol);
        } else {
            ctx.info(QStringLiteral("PCBDRAG: unknown gesture '%1' — PICK, COMPONENT, SEGMENT or "
                                    "END")
                         .arg(verb));
            return Step::cancelled();
        }

        if (grid > 0.0 && plan.ok) {
            const Vec2d snapped{std::round(plan.delta.x / grid) * grid,
                                std::round(plan.delta.y / grid) * grid};
            // Re-plan from the snapped delta: a part keeps its sub-grid offset and
            // moves by whole steps, and every follower of a segment follows the
            // same corrected delta.
            const Vec2d to = plan.from + snapped;
            if (plan.kind == pcb::DragKind::Component) {
                plan = pcb::planComponentDrag(ctx.doc(), plan.ref, plan.from, to);
                plan.object = plan.ref;
            } else {
                // Same press, same answer: the re-plan asks dragTargetAt too, so a
                // grid step cannot change WHICH object the gesture holds — and with
                // the intent the press was armed with (PCB-20), not another one.
                const pcb::DragIntent againIntent = plan.kind == pcb::DragKind::Endpoint
                                                        ? pcb::DragIntent::StretchEnd
                                                        : pcb::DragIntent::Select;
                const pcb::DragTarget again =
                    pcb::dragTargetAt(ctx.doc(), plan.from, tol, againIntent);
                plan = plan.kind == pcb::DragKind::Segment
                           ? pcb::planSegmentDrag(ctx.doc(), again.id, plan.from, to, tol)
                           : pcb::planEndpointDrag(ctx.doc(), again.id, plan.from, to, tol);
            }
        }
        if (!plan.ok) {
            ctx.info(QStringLiteral("PCBDRAG %1: %2").arg(verb, plan.error));
            return Step::cancelled();
        }

        // The gesture, whole: one transaction, and the design rules run around
        // the move — a drag that creates a short says so here.
        const pcb::DragOutcome out = pcb::performDrag(ctx.doc(), plan, !nodrc);
        const pcb::DragPlan& written = out.plan;
        if (!written.ok) {
            ctx.info(QStringLiteral("PCBDRAG %1: %2").arg(verb, written.error));
            return Step::cancelled();
        }

        ctx.info(QStringLiteral("PCBDRAG %1 %2: (%3, %4) → (%5, %6), delta (%7, %8); %9 "
                                "entit(ies) moved, %10 followed — one undo restores the board")
                     .arg(verb,
                          written.object,
                          QString::number(written.from.x, 'f', 3),
                          QString::number(written.from.y, 'f', 3),
                          QString::number(written.to.x, 'f', 3),
                          QString::number(written.to.y, 'f', 3),
                          QString::number(written.delta.x, 'f', 3),
                          QString::number(written.delta.y, 'f', 3),
                          QString::number(written.entities),
                          QString::number(written.dragged)));
        for (const QString& note : written.notes)
            ctx.info(QStringLiteral("  %1").arg(note));

        // PCB-UX2 — the net is the thing a stretch answers for: say whether it was
        // measured joined, in the same breath as the geometry.
        if (out.join.ran) {
            ctx.info(QStringLiteral("  net %1: %2 island(s) before, %3 after — %4")
                         .arg(out.join.net)
                         .arg(out.join.islandsBefore)
                         .arg(out.join.islandsAfter)
                         .arg(out.join.islandsAfter <= out.join.islandsBefore
                                  ? QStringLiteral("still joined (PCBRATSNEST %1 edge(s))")
                                        .arg(out.join.edgesAfter)
                                  : QStringLiteral("TORN")));
        }

        if (!out.hasDesign) {
            ctx.info(QStringLiteral("  PCBDRC: not run (%1)")
                         .arg(nodrc ? QStringLiteral("NODRC was asked")
                                    : QStringLiteral("the document declares no design model")));
        } else if (out.violationsAfter == 0) {
            ctx.info(QStringLiteral("  PCBDRC: 0 violation(s) after the drag (%1 before) — "
                                    "nothing was introduced")
                         .arg(out.violationsBefore));
        } else {
            const int introduced = out.violationsAfter - out.violationsBefore;
            ctx.info(QStringLiteral("  PCBDRC: %1 violation(s) after the drag (%2 before, %3 "
                                    "%4) — named:")
                         .arg(out.violationsAfter)
                         .arg(out.violationsBefore)
                         .arg(introduced >= 0 ? QStringLiteral("+") : QStringLiteral(""))
                         .arg(introduced));
            for (const QString& named : out.namedAfter)
                ctx.info(QStringLiteral("    %1").arg(named));
            if (out.notListedAfter > 0)
                ctx.info(QStringLiteral("    … %1 more (run PCBDRC for the full report)")
                             .arg(out.notListedAfter));
        }
        ctx.selection().clear();
        return Step::done();
    }

private:
    void reportTarget(CommandContext& ctx, const Vec2d& p, double tol,
                      pcb::DragIntent intent)
    {
        const pcb::DragTarget t = pcb::dragTargetAt(ctx.doc(), p, tol, intent);
        // PCB-20 — the claim this press did NOT take, said out loud: it is what the
        // hand needs to know when it pressed a pad to stretch a track and got the
        // part (or the other way round). Named, never silent.
        const QString other =
            t.stretch.valid()
                ? QStringLiteral(" — net %1 ends here at (%2, %3): %4")
                      .arg(t.stretch.net.isEmpty() ? QStringLiteral("(none)") : t.stretch.net,
                           QString::number(t.stretch.node.x, 'f', 3),
                           QString::number(t.stretch.node.y, 'f', 3),
                           intent == pcb::DragIntent::StretchEnd
                               ? QStringLiteral("that end is what this press grabbed")
                               : QStringLiteral("Shift+drag (PICK … STRETCH) stretches it"))
                : QString();
        if (t.kind == pcb::DragKind::None) {
            ctx.info(QStringLiteral("PCBDRAG PICK (%1, %2): nothing draggable%3%4")
                         .arg(p.x, 0, 'f', 3)
                         .arg(p.y, 0, 'f', 3)
                         .arg(t.refusal.isEmpty() ? QString()
                                                  : QStringLiteral(" — %1").arg(t.refusal))
                         .arg(other));
            return;
        }
        ctx.info(QStringLiteral("PCBDRAG PICK (%1, %2): %3 %4, anchor (%5, %6), net %7, layer %8%9")
                     .arg(p.x, 0, 'f', 3)
                     .arg(p.y, 0, 'f', 3)
                     .arg(QLatin1String(pcb::dragKindName(t.kind)))
                     .arg(t.object.isEmpty() ? QStringLiteral("(unnamed)") : t.object)
                     .arg(t.anchor.x, 0, 'f', 3)
                     .arg(t.anchor.y, 0, 'f', 3)
                     .arg(t.net.isEmpty() ? QStringLiteral("(none)") : t.net)
                     .arg(t.layer)
                     .arg(other));
    }
};

std::unique_ptr<Command> makePcbdrag() { return std::make_unique<PcbdragCommand>(); }

} // namespace

void registerPcbDragCommands(CommandProcessor& p)
{
    p.registerCommand(&makePcbdrag);
}

} // namespace viki
