#include "CommandProcessor.h"

#include <BRepPrimAPI_MakeCylinder.hxx>
#include <gp_Ax2.hxx>

#include "doc/EntityFactory.h"
#include "doc/Entities.h"
#include "render/DrawingProjection.h"
#include "render/HitTest.h"
#include "render/StandardViews.h"
#include "solid/FeatureTree.h"
#include "io/StlIo.h"
#include "solid/SolidEntity.h"
#include "solid/SolidOps.h"

// M7: WORKPLANE, EXTRUDE, REVOLVE, UNION/SUBTRACT/INTERSECT.
// The work plane lives in the CommandContext-free document? No — v1 keeps a
// per-command explicit approach: EXTRUDE/REVOLVE ask for the profile ids and
// use the current WORKPLANE Z offset stored in a process-wide setting on the
// context. Simplicity first; face planes arrive with the 3D GUI.

namespace viki {
namespace {

// WORKPLANE [XY|XZ|YZ] [OFFSET d]   (the sketch-on-face plane is set from the
// 3D view). World-aligned sketch planes — the starting point of a blank 3D
// project.
//
// The three frames are DETERMINISTIC and computed BY HAND (never via
// gp_Pln::XAxis(), whose in-plane axes are arbitrary — the 90°-rotated
// face-sketch bug, see docs/LESSONS.md). Each frame is chosen so its matching
// standard view (views::standardViewDir, StandardViews.cpp) reads the sketch
// right side up: screen-right = camera dir × up must equal the sketch u axis,
// and screen-up must equal v ( = n × u, the WorkPlane convention).
//
//   XY (top)  : u=+X, v=+Y, n=+Z.  TOP looks along -Z, up +Y
//               → right = (−Z)×(+Y) = +X = u, up = +Y = v.
//               Sketch (a,b), OFFSET d → world (a, b, d).
//   XZ (front): u=+X, v=+Z, n=−Y.  FRONT looks along +Y, up +Z
//               → right = (+Y)×(+Z) = +X = u, up = +Z = v; the normal −Y
//               faces the FRONT camera, so EXTRUDE grows toward the viewer.
//               Sketch (a,b), OFFSET d → world (a, −d, b).
//   YZ (right): u=+Y, v=+Z, n=+X.  RIGHT looks along -X, up +Z
//               → right = (−X)×(+Z) = +Y = u, up = +Z = v; the normal +X
//               faces the RIGHT camera.
//               Sketch (a,b), OFFSET d → world (d, a, b).
//
// OFFSET d always shifts the plane ALONG ITS NORMAL: origin = d·n.
// Back-compat is strict: bare WORKPLANE → XY at Z=0, WORKPLANE OFFSET d → XY
// at Z=d (the legacy grammar, where OFFSET implies the XY plane).
class WorkplaneCommand : public Command {
public:
    const char* name() const override { return "WORKPLANE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("Work plane [XY/XZ/YZ/OFFSET] <XY>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0: // plane keyword (or legacy OFFSET = XY plane, offset follows)
            if (v.kind == InputValue::Kind::Keyword) {
                const QString k = v.text.toUpper();
                if (k == QLatin1String("OFFSET")) {
                    m_stage = 2;
                    return Step::cont(InputKind::Distance,
                                      QStringLiteral("Z offset:"));
                }
                if (k == QLatin1String("XY") || k == QLatin1String("XZ") ||
                    k == QLatin1String("YZ")) {
                    m_plane = k;
                    m_stage = 1;
                    return Step::cont(
                        InputKind::Keyword,
                        QStringLiteral("Offset along the normal [OFFSET] <0>:"));
                }
                // A foreign token (the next command of a .vks line/script):
                // apply the historic XY default and hand it back unconsumed.
                return applyRepush(ctx);
            }
            // Finish: world XY (the historic default).
            return apply(ctx, 0.0);
        case 1: // optional OFFSET after an explicit plane keyword
            if (v.kind == InputValue::Kind::Keyword) {
                if (v.text.toUpper() == QLatin1String("OFFSET")) {
                    m_stage = 2;
                    return Step::cont(InputKind::Distance,
                                      QStringLiteral("Offset distance:"));
                }
                // Foreign token = the next command: no offset, repush it.
                return applyRepush(ctx);
            }
            return apply(ctx, 0.0); // Finish (or a click): no offset
        case 2: // offset value
            if (v.kind != InputValue::Kind::Number)
                return Step::cancelled();
            return apply(ctx, v.number);
        }
        return Step::cancelled();
    }

private:
    // Apply with no offset AND flag the terminating token as unconsumed so
    // the processor re-dispatches it as the next command (.vks/.scr flow).
    Step applyRepush(CommandContext& ctx)
    {
        Step s = apply(ctx, 0.0);
        s.repush = true;
        return s;
    }

    Step apply(CommandContext& ctx, double offset)
    {
        // Hand-built axes (see the table above) — NOT derived from OCCT.
        gp_Dir u(1, 0, 0), n(0, 0, 1); // XY
        if (m_plane == QLatin1String("XZ")) {
            u = gp_Dir(1, 0, 0);
            n = gp_Dir(0, -1, 0);
        } else if (m_plane == QLatin1String("YZ")) {
            u = gp_Dir(0, 1, 0);
            n = gp_Dir(1, 0, 0);
        }
        const gp_Pnt origin(offset * n.X(), offset * n.Y(), offset * n.Z());
        documentWorkplane(ctx.doc()) = WorkPlane{origin, n, u};
        ctx.doc().clearExtraSnapPoints(); // drop any sketch-on-face reference snaps
        if (m_plane == QLatin1String("XZ"))
            ctx.info(QStringLiteral("work plane: XZ (front) at Y=%1").arg(-offset));
        else if (m_plane == QLatin1String("YZ"))
            ctx.info(QStringLiteral("work plane: YZ (right) at X=%1").arg(offset));
        else
            ctx.info(QStringLiteral("work plane: XY at Z=%1").arg(offset));
        return Step::done();
    }

    QString m_plane = QStringLiteral("XY");
    int m_stage = 0;
};

// EXTRUDE height [New/Join/Cut/Symmetric] (target) ids
// Numeric height first (before any selection), then the mode keyword. For
// Join/Cut a target solid is picked; then the profile entities are consumed.
class ExtrudeCommand : public Command {
public:
    const char* name() const override { return "EXTRUDE"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.selection().isEmpty()) {
            m_ids = ctx.selection().ids();
            ctx.selection().clear();
        }
        return Step::cont(InputKind::Distance, QStringLiteral("Extrusion height:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0: // height
            if (v.kind != InputValue::Kind::Number)
                return Step::cancelled();
            m_height = v.number;
            m_stage = 1;
            return Step::cont(InputKind::Keyword,
                              QStringLiteral("Mode [New/Join/Cut/Symmetric] <New>:"));
        case 1: // mode keyword (Finish / Enter keeps the default New)
            if (v.kind == InputValue::Kind::Keyword) {
                const QString k = v.text.toUpper();
                // A bare id at the mode prompt (e.g. "EXTRUDE 20 1") means the
                // user skipped the mode: default New and this is the first
                // profile id. Keep the pre-modes call form working.
                bool digits = !k.isEmpty();
                for (const QChar c : k)
                    digits = digits && c.isDigit();
                if (digits) {
                    m_mode = solidops::ExtrudeMode::NewBody;
                    m_ids.push_back(k.toLongLong());
                    m_stage = 3;
                    return Step::cont(InputKind::EntitySet,
                                      QStringLiteral("Select profiles:"));
                }
                if (k == QLatin1String("NEW") || k == QLatin1String("N"))
                    m_mode = solidops::ExtrudeMode::NewBody;
                else if (k == QLatin1String("JOIN") || k == QLatin1String("J"))
                    m_mode = solidops::ExtrudeMode::Join;
                else if (k == QLatin1String("CUT") || k == QLatin1String("C"))
                    m_mode = solidops::ExtrudeMode::Cut;
                else if (k == QLatin1String("SYMMETRIC") || k == QLatin1String("S"))
                    m_mode = solidops::ExtrudeMode::Symmetric;
                else
                    return Step::cancelled();
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            if (m_mode == solidops::ExtrudeMode::Join ||
                m_mode == solidops::ExtrudeMode::Cut) {
                m_stage = 2; // ask for the target next
                return Step::cont(InputKind::EntitySet,
                                  QStringLiteral("Pick target solid:"));
            }
            m_stage = 3;
            if (!m_ids.empty())
                return build(ctx);
            // Do NOT resolve a sketch here: the SAME line may still carry
            // explicit ids (EXTRUDE 20 SYMMETRIC 1); they are fed at stage 3.
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Select profile entities:"));
        case 2: // target solid (Join/Cut only)
            if (v.kind == InputValue::Kind::EntityRef)
                m_target = v.entityRef;
            else if (v.kind == InputValue::Kind::EntitySet && !v.entitySet.empty())
                m_target = v.entitySet.front();
            else
                return Step::cancelled();
            m_stage = 3;
            if (!m_ids.empty())
                return build(ctx);
            // Same as above: keep the profile stage for ids later on the line.
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Select profile entities:"));
        case 3: // profile entities
            switch (v.kind) {
            case InputValue::Kind::EntitySet:
                // Append: a leading id may already have been captured at the
                // mode prompt (legacy "EXTRUDE h id id ..." form).
                m_ids.insert(m_ids.end(), v.entitySet.begin(), v.entitySet.end());
                return build(ctx);
            case InputValue::Kind::EntityRef:
                m_ids.push_back(v.entityRef);
                return Step::cont(InputKind::EntitySet, QStringLiteral("Select profiles:"));
            case InputValue::Kind::Finish:
                return m_ids.empty() ? useSketchProfile(ctx) : build(ctx);
            default:
                return Step::cancelled();
            }
        default:
            return Step::cancelled();
        }
    }

public:
    // Live ghost once profiles are picked: blue = material added (New/Join/
    // Symmetric), red = removed (Cut). The prism itself is the preview.
    bool preview3d(CommandContext& ctx, const Vec2d&, Preview3d& out) override
    {
        if (m_ids.empty() || std::fabs(m_height) < 1e-9)
            return false;
        const WorkPlane plane = profilePlane(ctx);
        const auto wires = solidops::wiresFromEntities(ctx.doc(), m_ids, plane);
        if (!wires.ok)
            return false;
        const auto ghost = solidops::extrudeWires(
            wires.wires, m_height, plane,
            m_mode == solidops::ExtrudeMode::Symmetric
                ? solidops::ExtrudeMode::Symmetric
                : solidops::ExtrudeMode::NewBody,
            {});
        if (!ghost.ok)
            return false;
        out.shape = ghost.shape;
        out.effect = m_mode == solidops::ExtrudeMode::Cut
                         ? Preview3d::Effect::Remove
                         : Preview3d::Effect::Add;
        return true;
    }

private:
    // Profiles that belong to a SKETCH extrude on THAT sketch's plane
    // (Fusion semantics) — picking a sketch circle in the 3D view must
    // not depend on whatever the document work plane happens to be.
    WorkPlane profilePlane(CommandContext& ctx) const
    {
        WorkPlane plane = documentWorkplane(ctx.doc());
        int64_t commonSketch = 0;
        bool allSame = !m_ids.empty();
        for (const EntityId id : m_ids) {
            const int64_t s = ctx.doc().entitySketch(id);
            if (commonSketch == 0)
                commonSketch = s;
            allSame = allSame && s != 0 && s == commonSketch;
        }
        if (allSame && commonSketch != 0)
            if (const SketchInfo* info = ctx.doc().sketchById(commonSketch))
                plane = info->plane;
        return plane;
    }

    // SOLID-UX1 — the one-gesture path: `EXTRUDE <h>` with NO ids uses the
    // sketch the user just finished. ✓ Finish closes the sketch (activeSketch
    // becomes 0) but keeps its tagged entities, so fall back on the newest
    // sketch in the registry. Every refusal is NAMED: quiet cancellation was
    // what made the 2D→3D path look broken in the GUI and in headless CLI.
    Step useSketchProfile(CommandContext& ctx)
    {
        const std::vector<SketchInfo>& sketches = ctx.doc().sketches();
        const SketchInfo* info = ctx.doc().sketchById(ctx.doc().activeSketch());
        if (!info && !sketches.empty())
            info = &sketches.back();

        if (!info) {
            return Step::refused(QStringLiteral(
                "EXTRUDE refused: no sketch is open — draw a closed profile "
                "with Solids > New sketch then EXTRUDE, or give profile ids "
                "(EXTRUDE <h> <id>)"));
        }
        std::vector<EntityId> ids = ctx.doc().sketchEntities(info->id);
        if (ids.empty()) {
            return Step::refused(QStringLiteral(
                "EXTRUDE refused: sketch '%1' (#%2) has no geometry — draw a "
                "closed profile in it first").arg(info->name).arg(info->id));
        }
        // Check the closure HERE so the refusal names the sketch. build() runs
        // the same wire check again, but its generic message has no sketch name.
        const auto wires = solidops::wiresFromEntities(ctx.doc(), ids, info->plane);
        if (!wires.ok) {
            return Step::refused(QStringLiteral(
                "EXTRUDE refused: sketch '%1' (#%2) profile is not closed: %3")
                                     .arg(info->name)
                                     .arg(info->id)
                                     .arg(wires.message));
        }
        m_ids = std::move(ids);
        ctx.info(QStringLiteral("EXTRUDE: using sketch '%1' (#%2, %3 entities)")
                     .arg(info->name)
                     .arg(info->id)
                     .arg(qlonglong(m_ids.size())));
        return build(ctx);
    }

    Step build(CommandContext& ctx)
    {
        const WorkPlane plane = profilePlane(ctx);
        const auto wires = solidops::wiresFromEntities(ctx.doc(), m_ids, plane);
        if (!wires.ok) {
            ctx.info(wires.message);
            return Step::cancelled();
        }
        TopoDS_Shape targetShape;
        if (m_mode == solidops::ExtrudeMode::Join ||
            m_mode == solidops::ExtrudeMode::Cut) {
            auto* t = dynamic_cast<SolidEntity*>(ctx.doc().entity(m_target));
            if (!t) {
                ctx.info(QStringLiteral("target must be a solid"));
                return Step::cancelled();
            }
            targetShape = t->shape();
        }
        const auto solid =
            solidops::extrudeWires(wires.wires, m_height, plane, m_mode, targetShape);
        if (!solid.ok) {
            ctx.info(solid.message);
            return Step::cancelled();
        }
        ctx.doc().beginTransaction(QStringLiteral("EXTRUDE"));
        // Profiles that belong to a sketch are KEPT — the sketch is a
        // reusable reference (Fusion keeps sketches). Untagged profiles are
        // consumed as before.
        for (const EntityId id : m_ids)
            if (ctx.doc().entitySketch(id) == 0)
                ctx.doc().removeEntity(id);
        if (m_mode == solidops::ExtrudeMode::Join ||
            m_mode == solidops::ExtrudeMode::Cut)
            ctx.doc().removeEntity(m_target);
        const EntityId sid =
            ctx.doc().addEntity(std::make_unique<SolidEntity>(solid.shape));
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("solid %1 created (height %2)").arg(sid).arg(m_height));
        return Step::done();
    }

    int m_stage = 0;
    std::vector<EntityId> m_ids;
    double m_height = 10.0;
    solidops::ExtrudeMode m_mode = solidops::ExtrudeMode::NewBody;
    EntityId m_target = 0;
};

// REVOLVE angle_deg axis_p1 axis_p2 ids
class RevolveCommand : public Command {
public:
    const char* name() const override { return "REVOLVE"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.selection().isEmpty()) {
            m_ids = ctx.selection().ids();
            ctx.selection().clear();
        }
        return Step::cont(InputKind::Number,
                          QStringLiteral("Revolution angle (degrees) <360>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0:
            if (v.kind == InputValue::Kind::Number)
                m_angle = std::clamp(v.number, 1.0, 360.0) * M_PI / 180.0;
            else if (v.kind != InputValue::Kind::Finish)
                return Step::cancelled();
            m_stage = 1;
            return Step::cont(InputKind::Point, QStringLiteral("Axis first point:"));
        case 1:
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            m_axisA = v.point;
            m_stage = 2;
            ctx.setLastPoint(v.point);
            return Step::cont(InputKind::Point, QStringLiteral("Axis second point:"));
        case 2:
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            m_axisB = v.point;
            m_stage = 3;
            if (!m_ids.empty())
                return build(ctx);
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Select profile entities:"));
        case 3:
            if (v.kind == InputValue::Kind::EntitySet) {
                m_ids = v.entitySet;
                return build(ctx);
            }
            if (v.kind == InputValue::Kind::EntityRef) {
                m_ids.push_back(v.entityRef);
                return Step::cont(InputKind::EntitySet, QStringLiteral("Select profiles:"));
            }
            if (v.kind == InputValue::Kind::Finish && !m_ids.empty())
                return build(ctx);
            return Step::cancelled();
        default:
            return Step::cancelled();
        }
    }

private:
    Step build(CommandContext& ctx)
    {
        const WorkPlane plane = documentWorkplane(ctx.doc());
        const auto wires = solidops::wiresFromEntities(ctx.doc(), m_ids, plane);
        if (!wires.ok) {
            ctx.info(wires.message);
            return Step::cancelled();
        }
        const auto solid =
            solidops::revolveWires(wires.wires, m_axisA, m_axisB, m_angle, plane);
        if (!solid.ok) {
            ctx.info(solid.message);
            return Step::cancelled();
        }
        ctx.doc().beginTransaction(QStringLiteral("REVOLVE"));
        // Sketch-tagged profiles are kept (reusable reference); untagged
        // ones are consumed — same contract as EXTRUDE.
        for (const EntityId id : m_ids)
            if (ctx.doc().entitySketch(id) == 0)
                ctx.doc().removeEntity(id);
        const EntityId sid =
            ctx.doc().addEntity(std::make_unique<SolidEntity>(solid.shape));
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("solid %1 created").arg(sid));
        return Step::done();
    }

    int m_stage = 0;
    double m_angle = 2.0 * M_PI;
    Vec2d m_axisA, m_axisB;
    std::vector<EntityId> m_ids;
};

// UNION/SUBTRACT/INTERSECT id-a id-b  → replaces both with the result.
class BooleanCommand : public Command {
public:
    explicit BooleanCommand(solidops::BoolOp op) : m_op(op) {}
    const char* name() const override
    {
        switch (m_op) {
        case solidops::BoolOp::Union: return "UNION";
        case solidops::BoolOp::Subtract: return "SUBTRACT";
        case solidops::BoolOp::Intersect: return "INTERSECT";
        }
        return "UNION";
    }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::EntitySet,
                          QStringLiteral("Select two solids (ids):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind != InputValue::Kind::EntitySet || v.entitySet.size() != 2)
            return Step::cancelled();
        auto* sa = dynamic_cast<SolidEntity*>(ctx.doc().entity(v.entitySet[0]));
        auto* sb = dynamic_cast<SolidEntity*>(ctx.doc().entity(v.entitySet[1]));
        if (!sa || !sb) {
            ctx.info(QStringLiteral("both ids must be solids"));
            return Step::cancelled();
        }
        const auto out = solidops::booleanOp(sa->shape(), sb->shape(), m_op);
        if (!out.ok) {
            ctx.info(out.message);
            return Step::cancelled();
        }
        ctx.doc().beginTransaction(QLatin1String(name()));
        ctx.doc().removeEntity(v.entitySet[0]);
        ctx.doc().removeEntity(v.entitySet[1]);
        const EntityId sid =
            ctx.doc().addEntity(std::make_unique<SolidEntity>(out.shape));
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("solid %1 created").arg(sid));
        return Step::done();
    }

private:
    solidops::BoolOp m_op;
};

// HOLE diameter (depth | T=through) center-point solid-id
// Numeric params come first (the greedy EntitySet must not eat them).
class HoleCommand : public Command {
public:
    const char* name() const override { return "HOLE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Distance, QStringLiteral("Hole diameter:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0: // diameter
            if (v.kind != InputValue::Kind::Number || v.number <= 0)
                return Step::cancelled();
            m_diameter = v.number;
            m_stage = 1;
            return Step::cont(InputKind::Distance,
                              QStringLiteral("Depth or [T=through]:"));
        case 1: // depth or Through
            if (v.kind == InputValue::Kind::Keyword && v.text == QLatin1String("T")) {
                m_through = true;
            } else if (v.kind == InputValue::Kind::Number && v.number > 0) {
                m_depth = v.number;
            } else {
                return Step::cancelled();
            }
            m_stage = 2;
            return Step::cont(InputKind::Point, QStringLiteral("Hole center:"));
        case 2: // center point
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            m_center = v.point;
            ctx.setLastPoint(v.point);
            m_stage = 3;
            return Step::cont(InputKind::EntitySet, QStringLiteral("Pick target solid:"));
        case 3: // target solid
            if (v.kind == InputValue::Kind::EntityRef)
                return build(ctx, v.entityRef);
            if (v.kind == InputValue::Kind::EntitySet && !v.entitySet.empty())
                return build(ctx, v.entitySet.front());
            return Step::cancelled();
        default:
            return Step::cancelled();
        }
    }

    // Fusion-style ghost: a red translucent cylinder of the bore, following
    // the cursor while the centre is being placed (then pinned at the chosen
    // centre while the target solid is picked).
    bool preview3d(CommandContext& ctx, const Vec2d& cursor, Preview3d& out) override
    {
        if (m_stage < 2)
            return false; // diameter/depth not set yet — nothing meaningful
        const WorkPlane plane = documentWorkplane(ctx.doc());
        const Vec2d at = m_stage == 2 ? cursor : m_center;
        // A through bore's true extent needs the target solid; before it is
        // known, straddle the plane with a generous visual length.
        const double len =
            m_through ? std::max(m_depth, m_diameter * 6.0) : m_depth;
        const gp_Pnt base = solidops::planePoint3d(at, plane);
        const gp_Dir into(gp_Vec(plane.normal).Reversed()); // bore into material
        const gp_Pnt origin =
            m_through ? base.Translated(gp_Vec(plane.normal) * (len * 0.5)) : base;
        const TopoDS_Shape ghost =
            BRepPrimAPI_MakeCylinder(gp_Ax2(origin, into), m_diameter / 2.0, len)
                .Shape();
        if (ghost.IsNull())
            return false;
        out.shape = ghost;
        out.effect = Preview3d::Effect::Remove;
        return true;
    }

private:
    Step build(CommandContext& ctx, EntityId target)
    {
        auto* solid = dynamic_cast<SolidEntity*>(ctx.doc().entity(target));
        if (!solid) {
            ctx.info(QStringLiteral("target must be a solid"));
            return Step::cancelled();
        }
        const WorkPlane plane = documentWorkplane(ctx.doc());
        const auto out = solidops::makeHole(solid->shape(), plane, m_center,
                                            m_diameter, m_depth, m_through);
        if (!out.ok) {
            ctx.info(out.message);
            return Step::cancelled();
        }
        // Parametric history: the hole stays EDITABLE after placement. The
        // new solid inherits the target's tree when it has one; otherwise the
        // history starts from the target's brep. Built BEFORE removeEntity —
        // `solid` dies with the target.
        auto tree = std::make_unique<FeatureTree>();
        if (solid->features)
            *tree = *solid->features;
        else
            tree->addNode(FeatureNode::makeBaseShape(solid->shape()));
        tree->addNode(
            FeatureNode::makeHole(plane, m_center, m_diameter, m_depth, m_through));

        ctx.doc().beginTransaction(QStringLiteral("HOLE"));
        ctx.doc().removeEntity(target);
        auto holed = std::make_unique<SolidEntity>(out.shape);
        holed->features = std::move(tree);
        const EntityId sid = ctx.doc().addEntity(std::move(holed));
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("hole (d=%1) in solid %2").arg(m_diameter).arg(sid));
        return Step::done();
    }

    int m_stage = 0;
    double m_diameter = 5.0;
    double m_depth = 10.0;
    bool m_through = false;
    Vec2d m_center;
};

std::unique_ptr<Command> makeUnion()
{
    return std::make_unique<BooleanCommand>(solidops::BoolOp::Union);
}
std::unique_ptr<Command> makeSubtract()
{
    return std::make_unique<BooleanCommand>(solidops::BoolOp::Subtract);
}
std::unique_ptr<Command> makeIntersect()
{
    return std::make_unique<BooleanCommand>(solidops::BoolOp::Intersect);
}

// A SolidEntity clone-with-fields helper for SPLIT/COMBINE: the new piece
// inherits the source solid's layer, color, component and transparency.
std::unique_ptr<SolidEntity> solidLike(const TopoDS_Shape& shape,
                                       int64_t layerId, const ColorSpec& color,
                                       const QString& component,
                                       double transparency)
{
    auto e = std::make_unique<SolidEntity>(shape);
    e->setLayerId(layerId);
    e->setColor(color);
    e->component = component;
    e->transparency = transparency;
    return e;
}

// SPLIT [XY/XZ/YZ/Solid] offset|tool-id target-id — Fusion "Split Body".
// Plane modes cut the target by a principal plane at `offset`; Solid mode
// cuts it by another solid's boundary. The target is replaced by the
// resulting pieces IN ONE TRANSACTION; every piece inherits the target's
// layer/color/component/transparency. Numeric/keyword params come BEFORE the
// entity picks (the greedy EntitySet would eat the offset otherwise).
class SplitCommand : public Command {
public:
    const char* name() const override { return "SPLIT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("Split by [XY/XZ/YZ/Solid] <XY>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0: // plane keyword (Finish/Enter keeps the default XY)
            if (v.kind == InputValue::Kind::Keyword) {
                const QString k = v.text.toUpper();
                if (k == QLatin1String("XY"))
                    m_mode = Mode::XY;
                else if (k == QLatin1String("XZ"))
                    m_mode = Mode::XZ;
                else if (k == QLatin1String("YZ"))
                    m_mode = Mode::YZ;
                else if (k == QLatin1String("SOLID") || k == QLatin1String("S"))
                    m_mode = Mode::Solid;
                else
                    return Step::cancelled();
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            if (m_mode == Mode::Solid) {
                m_stage = 2;
                return Step::cont(
                    InputKind::EntitySet,
                    QStringLiteral("Pick tool solid then target solid:"));
            }
            m_stage = 1;
            return Step::cont(InputKind::Number,
                              QStringLiteral("Plane offset <0>:"));
        case 1: // plane offset along the plane's normal axis
            if (v.kind == InputValue::Kind::Number)
                m_offset = v.number;
            else if (v.kind != InputValue::Kind::Finish)
                return Step::cancelled();
            m_stage = 2;
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Pick solid to split:"));
        case 2: // entity picks (tool first in Solid mode, then the target)
            if (v.kind == InputValue::Kind::EntityRef)
                m_picks.push_back(v.entityRef);
            else if (v.kind == InputValue::Kind::EntitySet)
                m_picks.insert(m_picks.end(), v.entitySet.begin(),
                               v.entitySet.end());
            else
                return Step::cancelled();
            if (m_picks.size() >= picksNeeded())
                return build(ctx);
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Pick solid to split:"));
        default:
            return Step::cancelled();
        }
    }

private:
    enum class Mode { XY, XZ, YZ, Solid };

    size_t picksNeeded() const { return m_mode == Mode::Solid ? 2 : 1; }

    gp_Pln plane() const
    {
        switch (m_mode) {
        case Mode::XZ:
            return gp_Pln(gp_Pnt(0, m_offset, 0), gp_Dir(0, 1, 0));
        case Mode::YZ:
            return gp_Pln(gp_Pnt(m_offset, 0, 0), gp_Dir(1, 0, 0));
        default:
            return gp_Pln(gp_Pnt(0, 0, m_offset), gp_Dir(0, 0, 1));
        }
    }

    Step build(CommandContext& ctx)
    {
        const EntityId targetId = m_picks.back();
        auto* target = dynamic_cast<SolidEntity*>(ctx.doc().entity(targetId));
        if (!target) {
            ctx.info(QStringLiteral("SPLIT: target must be a solid"));
            return Step::cancelled();
        }
        std::vector<TopoDS_Shape> pieces;
        if (m_mode == Mode::Solid) {
            const EntityId toolId = m_picks.front();
            auto* tool = dynamic_cast<SolidEntity*>(ctx.doc().entity(toolId));
            if (!tool || toolId == targetId) {
                ctx.info(QStringLiteral("SPLIT: tool must be another solid"));
                return Step::cancelled();
            }
            pieces = solidops::splitSolid(target->shape(), tool->shape());
        } else {
            pieces = solidops::splitByPlane(target->shape(), plane());
        }
        if (pieces.size() < 2) {
            ctx.info(QStringLiteral(
                "SPLIT: the tool missed the solid — nothing was split"));
            return Step::cancelled();
        }
        // Copy the inherited fields BEFORE removeEntity invalidates `target`.
        const int64_t layerId = target->layerId();
        const ColorSpec color = target->color();
        const QString component = target->component;
        const double transparency = target->transparency;
        ctx.doc().beginTransaction(QStringLiteral("SPLIT"));
        ctx.doc().removeEntity(targetId);
        EntityId firstId = 0;
        for (const TopoDS_Shape& piece : pieces) {
            const EntityId id = ctx.doc().addEntity(
                solidLike(piece, layerId, color, component, transparency));
            if (firstId == 0)
                firstId = id;
        }
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("split into %1 pieces (ids from %2)")
                     .arg(pieces.size())
                     .arg(firstId));
        return Step::done();
    }

    int m_stage = 0;
    Mode m_mode = Mode::XY;
    double m_offset = 0.0;
    std::vector<EntityId> m_picks;
};

// COMBINE (alias FUSE): union 2+ solids into one body — Fusion "Combine/Join".
// The result inherits the FIRST solid's layer/color/component/transparency.
class CombineCommand : public Command {
public:
    const char* name() const override { return "COMBINE"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.selection().isEmpty()) {
            m_ids = ctx.selection().ids();
            ctx.selection().clear();
            if (m_ids.size() >= 2)
                return build(ctx);
        }
        return Step::cont(InputKind::EntitySet,
                          QStringLiteral("Select solids to combine (2+):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind == InputValue::Kind::EntitySet) {
            m_ids.insert(m_ids.end(), v.entitySet.begin(), v.entitySet.end());
            return m_ids.size() >= 2 ? build(ctx) : Step::cancelled();
        }
        if (v.kind == InputValue::Kind::EntityRef) {
            m_ids.push_back(v.entityRef);
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Select more (Finish when done):"));
        }
        if (v.kind == InputValue::Kind::Finish)
            return m_ids.size() >= 2 ? build(ctx) : Step::cancelled();
        return Step::cancelled();
    }

private:
    Step build(CommandContext& ctx)
    {
        std::vector<SolidEntity*> solids;
        for (const EntityId id : m_ids) {
            auto* s = dynamic_cast<SolidEntity*>(ctx.doc().entity(id));
            if (!s) {
                ctx.info(QStringLiteral("COMBINE: id %1 is not a solid").arg(id));
                return Step::cancelled();
            }
            solids.push_back(s);
        }
        TopoDS_Shape fused = solids.front()->shape();
        for (size_t i = 1; i < solids.size(); ++i) {
            const auto out = solidops::booleanOp(fused, solids[i]->shape(),
                                                 solidops::BoolOp::Union);
            if (!out.ok) {
                ctx.info(out.message);
                return Step::cancelled();
            }
            fused = out.shape;
        }
        // The result inherits the FIRST solid's fields (copied before removal).
        const SolidEntity* first = solids.front();
        const int64_t layerId = first->layerId();
        const ColorSpec color = first->color();
        const QString component = first->component;
        const double transparency = first->transparency;
        ctx.doc().beginTransaction(QStringLiteral("COMBINE"));
        for (const EntityId id : m_ids)
            ctx.doc().removeEntity(id);
        const EntityId sid = ctx.doc().addEntity(
            solidLike(fused, layerId, color, component, transparency));
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("solid %1 created (combine of %2 bodies)")
                     .arg(sid)
                     .arg(m_ids.size()));
        return Step::done();
    }

    std::vector<EntityId> m_ids;
};

// MEASURE3D  id-a id-b  — reports the minimum 3D distance (mm) between two
// solids. Read-only: no transaction, no mutation. The distance is surfaced via
// ctx.info (picked up by the CLI/GUI message channel).
class Measure3DCommand : public Command {
public:
    const char* name() const override { return "MEASURE3D"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::EntitySet,
                          QStringLiteral("Select two solids (ids):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind != InputValue::Kind::EntitySet || v.entitySet.size() != 2)
            return Step::cancelled();
        auto* sa = dynamic_cast<SolidEntity*>(ctx.doc().entity(v.entitySet[0]));
        auto* sb = dynamic_cast<SolidEntity*>(ctx.doc().entity(v.entitySet[1]));
        if (!sa || !sb) {
            ctx.info(QStringLiteral("both ids must be solids"));
            return Step::cancelled();
        }
        const double d = solidops::minDistance(sa->shape(), sb->shape());
        if (d < 0.0) {
            ctx.info(QStringLiteral("distance computation failed"));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("min distance = %1 mm").arg(d, 0, 'g', 12));
        return Step::done();
    }
};

// SWEEP: pick the profile entities, then a path entity. The profile is swept
// along the open path spine into a solid.
class SweepCommand : public Command {
public:
    const char* name() const override { return "SWEEP"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.selection().isEmpty()) {
            m_profileIds = ctx.selection().ids();
            ctx.selection().clear();
        }
        if (!m_profileIds.empty()) {
            m_stage = 1; // profiles came from the pre-selection; ask for the path
            return Step::cont(InputKind::EntitySet, QStringLiteral("Select path:"));
        }
        return Step::cont(InputKind::EntitySet,
                          QStringLiteral("Select profile entities:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (m_stage == 0) { // profile entities
            if (v.kind == InputValue::Kind::EntitySet && !v.entitySet.empty())
                m_profileIds = v.entitySet;
            else if (v.kind == InputValue::Kind::EntityRef)
                m_profileIds.push_back(v.entityRef);
            else if (v.kind != InputValue::Kind::Finish || m_profileIds.empty())
                return Step::cancelled();
            m_stage = 1;
            return Step::cont(InputKind::EntitySet, QStringLiteral("Select path:"));
        }
        // stage 1: path entity/entities
        std::vector<EntityId> pathIds;
        if (v.kind == InputValue::Kind::EntitySet && !v.entitySet.empty())
            pathIds = v.entitySet;
        else if (v.kind == InputValue::Kind::EntityRef)
            pathIds.push_back(v.entityRef);
        else
            return Step::cancelled();
        return build(ctx, pathIds);
    }

private:
    Step build(CommandContext& ctx, const std::vector<EntityId>& pathIds)
    {
        const WorkPlane plane = documentWorkplane(ctx.doc());
        const auto profiles = solidops::wiresFromEntities(ctx.doc(), m_profileIds, plane);
        if (!profiles.ok) {
            ctx.info(profiles.message);
            return Step::cancelled();
        }
        const auto path = solidops::pathWireFromEntities(ctx.doc(), pathIds, plane);
        if (!path.ok) {
            ctx.info(path.message);
            return Step::cancelled();
        }
        const auto solid = solidops::sweepProfile(profiles.wires, path.wires.front());
        if (!solid.ok) {
            ctx.info(solid.message);
            return Step::cancelled();
        }
        ctx.doc().beginTransaction(QStringLiteral("SWEEP"));
        for (const EntityId id : m_profileIds)
            ctx.doc().removeEntity(id);
        for (const EntityId id : pathIds)
            ctx.doc().removeEntity(id);
        const EntityId sid =
            ctx.doc().addEntity(std::make_unique<SolidEntity>(solid.shape));
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("solid %1 created (sweep)").arg(sid));
        return Step::done();
    }

    int m_stage = 0;
    std::vector<EntityId> m_profileIds;
};

// LOFT: pick 2+ profile entities in order; skin a solid through them.
class LoftCommand : public Command {
public:
    const char* name() const override { return "LOFT"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.selection().isEmpty()) {
            m_ids = ctx.selection().ids();
            ctx.selection().clear();
            if (m_ids.size() >= 2)
                return build(ctx);
        }
        return Step::cont(InputKind::EntitySet,
                          QStringLiteral("Select cross-sections in order (2+):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind == InputValue::Kind::EntitySet) {
            m_ids.insert(m_ids.end(), v.entitySet.begin(), v.entitySet.end());
            return m_ids.size() >= 2 ? build(ctx) : Step::cancelled();
        }
        if (v.kind == InputValue::Kind::EntityRef) {
            m_ids.push_back(v.entityRef);
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Select more (Finish when done):"));
        }
        if (v.kind == InputValue::Kind::Finish)
            return m_ids.size() >= 2 ? build(ctx) : Step::cancelled();
        return Step::cancelled();
    }

private:
    Step build(CommandContext& ctx)
    {
        const WorkPlane plane = documentWorkplane(ctx.doc());
        // Each cross-section is a single closed wire; build them one id at a time
        // so the loft section order matches the pick order.
        std::vector<TopoDS_Wire> sections;
        for (const EntityId id : m_ids) {
            const auto w = solidops::wiresFromEntities(ctx.doc(), {id}, plane);
            if (!w.ok || w.wires.empty()) {
                ctx.info(w.ok ? QStringLiteral("empty section") : w.message);
                return Step::cancelled();
            }
            sections.push_back(w.wires.front());
        }
        const auto solid = solidops::loftProfiles(sections, /*solid=*/true);
        if (!solid.ok) {
            ctx.info(solid.message);
            return Step::cancelled();
        }
        ctx.doc().beginTransaction(QStringLiteral("LOFT"));
        for (const EntityId id : m_ids)
            ctx.doc().removeEntity(id);
        const EntityId sid =
            ctx.doc().addEntity(std::make_unique<SolidEntity>(solid.shape));
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("solid %1 created (loft)").arg(sid));
        return Step::done();
    }

    std::vector<EntityId> m_ids;
};

// MAKEVIEW / DRAWINGVIEW  [view]  solid
// Derives a flat 2D drawing (mise en plan) from a picked solid via Hidden Line
// Removal, adding the visible projected edges as LineEntity segments in the 2D
// space. `view` is a standard-view name (TOP/FRONT/RIGHT/... default TOP); it
// sets the projection direction. Hidden edges are dropped in v1.
class MakeViewCommand : public Command {
public:
    const char* name() const override { return "MAKEVIEW"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.selection().isEmpty()) {
            m_ids = ctx.selection().ids();
            ctx.selection().clear();
        }
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("View [Top/Front/Back/Left/Right/"
                                         "Bottom/Iso] <Top>:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_stage) {
        case 0: // view name keyword (Finish/Enter keeps default Top)
            if (v.kind == InputValue::Kind::Keyword) {
                const QString k = v.text.toUpper();
                // A bare id here means the user skipped the view: default Top and
                // this is the solid id (keeps "MAKEVIEW 3" working).
                bool digits = !k.isEmpty();
                for (const QChar c : k)
                    digits = digits && c.isDigit();
                if (digits) {
                    m_ids.push_back(k.toLongLong());
                    return build(ctx);
                }
                m_view = k;
            } else if (v.kind != InputValue::Kind::Finish) {
                return Step::cancelled();
            }
            m_stage = 1;
            if (!m_ids.empty())
                return build(ctx);
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Pick solid to project:"));
        case 1: // solid id
            if (v.kind == InputValue::Kind::EntityRef)
                m_ids.push_back(v.entityRef);
            else if (v.kind == InputValue::Kind::EntitySet && !v.entitySet.empty())
                m_ids.push_back(v.entitySet.front());
            else
                return Step::cancelled();
            return build(ctx);
        default:
            return Step::cancelled();
        }
    }

private:
    Step build(CommandContext& ctx)
    {
        if (m_ids.empty())
            return Step::cancelled();
        auto* solid = dynamic_cast<SolidEntity*>(ctx.doc().entity(m_ids.front()));
        if (!solid) {
            ctx.info(QStringLiteral("MAKEVIEW: pick a solid"));
            return Step::cancelled();
        }
        const auto orient = views::standardViewDir(m_view);
        if (!orient) {
            ctx.info(QStringLiteral("MAKEVIEW: unknown view '%1'").arg(m_view));
            return Step::cancelled();
        }
        const DrawingProjection proj =
            render::projectToDrawing(solid->shape(), orient->dir);
        if (proj.visible.empty()) {
            ctx.info(QStringLiteral("MAKEVIEW: projection produced no edges"));
            return Step::cancelled();
        }
        ctx.doc().beginTransaction(QStringLiteral("MAKEVIEW"));
        int n = 0;
        for (const DrawingSegment& s : proj.visible) {
            // Skip degenerate chords.
            if (s.a.distanceTo(s.b) < 1e-7)
                continue;
            ctx.doc().addEntity(std::make_unique<LineEntity>(s.a, s.b));
            ++n;
        }
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("MAKEVIEW %1: %2 visible edges from solid %3")
                     .arg(m_view).arg(n).arg(m_ids.front()));
        return Step::done();
    }

    int m_stage = 0;
    QString m_view = QStringLiteral("TOP");
    std::vector<EntityId> m_ids;
};

// MESH2SOLID <solidId> [solidId...]
//
// Turn an imported STL mesh into real BREP geometry, so booleans, sections and
// MINDIST apply to it. Explicit on purpose: the result is faceted, and sewing
// costs one face per triangle, so the importer never does this on its own.
//
// Over kMeshToSolidMaxTriangles it refuses; VIKICAD_MESH2SOLID_MAX raises the
// cap for the rare case where you accept the cost (same escape-hatch idiom as
// VIKICAD_STEP_UDA).
class MeshToSolidCommand : public Command {
public:
    const char* name() const override { return "MESH2SOLID"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.selection().isEmpty()) {
            m_ids = ctx.selection().ids();
            ctx.selection().clear();
            return apply(ctx);
        }
        return Step::cont(InputKind::EntitySet,
                          QStringLiteral("Select imported mesh(es) to convert:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::EntitySet)
            m_ids.insert(m_ids.end(), v.entitySet.begin(), v.entitySet.end());
        else if (v.kind == InputValue::Kind::EntityRef)
            m_ids.push_back(v.entityRef);
        else
            return Step::cancelled();
        if (m_ids.empty())
            return Step::cont(InputKind::EntitySet,
                              QStringLiteral("Select imported mesh(es):"));
        return apply(ctx);
    }

private:
    Step apply(CommandContext& ctx)
    {
        // Convert everything BEFORE touching the document: a half-applied batch
        // where solid 3 converted and solid 5 failed is worse than a clean
        // refusal, and sewing can fail on any one of them.
        std::vector<std::pair<EntityId, MeshToSolidResult>> converted;
        for (const EntityId id : m_ids) {
            auto* solid = dynamic_cast<SolidEntity*>(ctx.doc().entity(id));
            if (!solid) {
                ctx.info(QStringLiteral("id %1 is not a solid").arg(id));
                return Step::cancelled();
            }
            if (!isMeshShape(solid->shape())) {
                ctx.info(QStringLiteral(
                             "solid %1 is already real geometry, not a mesh")
                             .arg(id));
                return Step::cancelled();
            }
            const int cap = qEnvironmentVariableIsSet("VIKICAD_MESH2SOLID_MAX")
                                ? qEnvironmentVariableIntValue("VIKICAD_MESH2SOLID_MAX")
                                : kMeshToSolidMaxTriangles;
            MeshToSolidResult r = meshToSolid(solid->shape(), cap);
            if (!r.ok || r.shape.IsNull()) {
                ctx.info(QStringLiteral("MESH2SOLID on %1: %2").arg(id).arg(r.error));
                return Step::cancelled();
            }
            converted.emplace_back(id, std::move(r));
        }

        ctx.doc().beginTransaction(QLatin1String(name()));
        for (auto& [id, r] : converted) {
            auto* mut = static_cast<SolidEntity*>(ctx.doc().beginModify(id));
            mut->setShape(r.shape);
            ctx.doc().endModify(id);
        }
        ctx.doc().commitTransaction();

        for (const auto& [id, r] : converted) {
            // Report the body count, not just "solid"/"shell" (issue #8): a
            // concatenated mesh sews into SEVERAL closed shells, and saying
            // "open shell" for that read as a failure when nothing was wrong.
            QString bodies;
            if (r.solids > 0)
                bodies = QStringLiteral("%1 closed solid%2")
                             .arg(r.solids)
                             .arg(r.solids == 1 ? QString() : QStringLiteral("s"));
            if (r.openShells > 0) {
                if (!bodies.isEmpty())
                    bodies += QStringLiteral(", ");
                bodies += QStringLiteral("%1 open shell%2")
                              .arg(r.openShells)
                              .arg(r.openShells == 1 ? QString()
                                                     : QStringLiteral("s"));
            }
            ctx.info(QStringLiteral("solid %1: %2 triangles sewn into %3 faces (%4)")
                         .arg(id)
                         .arg(r.triangles)
                         .arg(r.faces)
                         .arg(bodies));
            // Say it out loud when the winding had to be turned around: the
            // caller asked for a positive volume, and silently "fixing" it hides
            // that the source mesh was inside-out.
            if (r.reoriented > 0)
                ctx.info(QStringLiteral("  %1 shell(s) had inward-facing "
                                        "normals — reoriented so the volume "
                                        "comes out positive")
                             .arg(r.reoriented));
            if (!r.warning.isEmpty())
                ctx.info(QStringLiteral("  %1").arg(r.warning));
        }
        return Step::done();
    }

    std::vector<EntityId> m_ids;
};

template <typename T>
std::unique_ptr<Command> make()
{
    return std::make_unique<T>();
}

} // namespace

void registerSolidCommands(CommandProcessor& p)
{
    p.registerCommand(&make<MeshToSolidCommand>, {QStringLiteral("M2S")});
    p.registerCommand(&make<WorkplaneCommand>, {QStringLiteral("WP")});
    p.registerCommand(&make<ExtrudeCommand>, {QStringLiteral("EXT")});
    p.registerCommand(&make<RevolveCommand>, {QStringLiteral("REV")});
    p.registerCommand(&makeUnion);
    p.registerCommand(&makeSubtract, {QStringLiteral("SUB")});
    p.registerCommand(&makeIntersect, {QStringLiteral("INT")});
    p.registerCommand(&make<SplitCommand>, {QStringLiteral("SPLITBODY")});
    p.registerCommand(&make<CombineCommand>, {QStringLiteral("FUSE")});
    p.registerCommand(&make<HoleCommand>, {QStringLiteral("HO")});
    p.registerCommand(&make<SweepCommand>, {QStringLiteral("SW")});
    p.registerCommand(&make<LoftCommand>, {QStringLiteral("LO")});
    p.registerCommand(&make<Measure3DCommand>, {QStringLiteral("M3D")});
    p.registerCommand(&make<MakeViewCommand>,
                      {QStringLiteral("DRAWINGVIEW"), QStringLiteral("MV")});
}

} // namespace viki
