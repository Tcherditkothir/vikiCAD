#include "CommandProcessor.h"

#include "doc/Entities.h"
#include "geom/GeomUtil.h"

namespace viki {
namespace {

// ---- LINE ------------------------------------------------------------------

class LineCommand : public Command {
public:
    const char* name() const override { return "LINE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Point, QStringLiteral("Specify first point:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        switch (v.kind) {
        case InputValue::Kind::Point:
            if (!m_hasPrev) {
                m_prev = v.point;
                m_hasPrev = true;
            } else {
                if (!ctx.doc().inTransaction())
                    ctx.doc().beginTransaction(QStringLiteral("LINE"));
                ctx.doc().addEntity(std::make_unique<LineEntity>(m_prev, v.point));
                ++m_segments;
                m_prev = v.point;
            }
            ctx.setLastPoint(v.point);
            return Step::cont(InputKind::Point, QStringLiteral("Specify next point:"));
        case InputValue::Kind::Finish:
            if (m_segments == 0)
                return Step::cancelled();
            ctx.info(QStringLiteral("%1 line segment(s) drawn").arg(m_segments));
            return Step::done();
        case InputValue::Kind::Cancel:
            return Step::cancelled();
        default:
            return Step::cont(InputKind::Point, QStringLiteral("Specify next point:"));
        }
    }

    void previewAt(CommandContext&, const Vec2d& cursor, PrimitiveList& out) override
    {
        if (!m_hasPrev)
            return;
        StrokePrimitive s;
        s.points = {m_prev, cursor};
        out.strokes.push_back(std::move(s));
    }

private:
    Vec2d m_prev;
    bool m_hasPrev = false;
    int m_segments = 0;
};

// ---- CIRCLE ------------------------------------------------------------------
// Modes: center+radius (default), D (center+diameter value), 2P (diameter
// endpoints), 3P (three points on the circle).

class CircleCommand : public Command {
public:
    const char* name() const override { return "CIRCLE"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Point,
                          QStringLiteral("Specify center point or [2P/3P]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel || v.kind == InputValue::Kind::Finish)
            return Step::cancelled();

        if (v.kind == InputValue::Kind::Keyword) {
            if (v.text == QLatin1String("2P") && m_points.empty()) {
                m_mode = Mode::TwoPoint;
                return Step::cont(InputKind::Point,
                                  QStringLiteral("First diameter endpoint:"));
            }
            if (v.text == QLatin1String("3P") && m_points.empty()) {
                m_mode = Mode::ThreePoint;
                return Step::cont(InputKind::Point, QStringLiteral("First point:"));
            }
            if (v.text == QLatin1String("D") && m_mode == Mode::Center &&
                m_points.size() == 1) {
                m_diameter = true;
                return Step::cont(InputKind::Distance, QStringLiteral("Specify diameter:"));
            }
            return currentPrompt();
        }

        switch (m_mode) {
        case Mode::Center: {
            if (m_points.empty()) {
                if (v.kind != InputValue::Kind::Point)
                    return currentPrompt();
                m_points.push_back(v.point);
                ctx.setLastPoint(v.point);
                return Step::cont(InputKind::Distance,
                                  QStringLiteral("Specify radius or [D]:"));
            }
            double radius = 0;
            if (v.kind == InputValue::Kind::Number)
                radius = m_diameter ? v.number / 2.0 : v.number;
            else if (v.kind == InputValue::Kind::Point)
                radius = v.point.distanceTo(m_points[0]);
            return commit(ctx, m_points[0], radius);
        }
        case Mode::TwoPoint: {
            if (v.kind != InputValue::Kind::Point)
                return currentPrompt();
            m_points.push_back(v.point);
            ctx.setLastPoint(v.point);
            if (m_points.size() < 2)
                return Step::cont(InputKind::Point,
                                  QStringLiteral("Second diameter endpoint:"));
            return commit(ctx, (m_points[0] + m_points[1]) * 0.5,
                          m_points[0].distanceTo(m_points[1]) / 2.0);
        }
        case Mode::ThreePoint: {
            if (v.kind != InputValue::Kind::Point)
                return currentPrompt();
            m_points.push_back(v.point);
            ctx.setLastPoint(v.point);
            if (m_points.size() < 3)
                return Step::cont(InputKind::Point,
                                  m_points.size() == 1
                                      ? QStringLiteral("Second point:")
                                      : QStringLiteral("Third point:"));
            const auto c = circleFrom3Points(m_points[0], m_points[1], m_points[2]);
            if (!c) {
                ctx.info(QStringLiteral("points are collinear"));
                return Step::cancelled();
            }
            return commit(ctx, c->center, c->radius);
        }
        }
        return Step::cancelled();
    }

    void previewAt(CommandContext&, const Vec2d& cursor, PrimitiveList& out) override
    {
        std::optional<std::pair<Vec2d, double>> circle;
        std::vector<Vec2d> construction; // rubber lines to placed points
        switch (m_mode) {
        case Mode::Center:
            if (!m_points.empty() && !m_diameter) {
                circle = {{m_points[0], m_points[0].distanceTo(cursor)}};
                construction = {m_points[0], cursor};
            }
            break;
        case Mode::TwoPoint:
            if (m_points.size() == 1) {
                circle = {{(m_points[0] + cursor) * 0.5,
                           m_points[0].distanceTo(cursor) / 2.0}};
                construction = {m_points[0], cursor};
            }
            break;
        case Mode::ThreePoint:
            if (m_points.size() == 1) {
                construction = {m_points[0], cursor};
            } else if (m_points.size() == 2) {
                if (const auto c = circleFrom3Points(m_points[0], m_points[1], cursor))
                    circle = {{c->center, c->radius}};
                construction = {m_points[0], m_points[1], m_points[1], cursor};
            }
            break;
        }
        if (!construction.empty()) {
            for (size_t i = 0; i + 1 < construction.size(); i += 2) {
                StrokePrimitive line;
                line.points = {construction[i], construction[i + 1]};
                out.strokes.push_back(std::move(line));
            }
        }
        if (circle && circle->second > kGeomTol) {
            StrokePrimitive s;
            s.closed = true;
            flattenArc(circle->first, circle->second, 0, 2 * M_PI, 0.0, s.points);
            out.strokes.push_back(std::move(s));
        }
    }

private:
    enum class Mode { Center, TwoPoint, ThreePoint };

    Step currentPrompt() const
    {
        switch (m_mode) {
        case Mode::Center:
            return Step::cont(InputKind::Point,
                              m_points.empty()
                                  ? QStringLiteral("Specify center point or [2P/3P]:")
                                  : QStringLiteral("Specify radius or [D]:"));
        case Mode::TwoPoint:
            return Step::cont(InputKind::Point, QStringLiteral("Diameter endpoint:"));
        case Mode::ThreePoint:
            return Step::cont(InputKind::Point, QStringLiteral("Point on circle:"));
        }
        return Step::cancelled();
    }

    Step commit(CommandContext& ctx, const Vec2d& center, double radius)
    {
        if (radius <= kGeomTol) {
            ctx.info(QStringLiteral("radius must be positive"));
            return currentPrompt();
        }
        ctx.doc().beginTransaction(QStringLiteral("CIRCLE"));
        ctx.doc().addEntity(std::make_unique<CircleEntity>(center, radius));
        ctx.doc().commitTransaction();
        return Step::done();
    }

    Mode m_mode = Mode::Center;
    std::vector<Vec2d> m_points;
    bool m_diameter = false;
};

// ---- ARC ---------------------------------------------------------------------
// Modes: 3 points (default) or CE (center, start point, end direction).

class ArcCommand : public Command {
public:
    const char* name() const override { return "ARC"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Point,
                          QStringLiteral("Specify start point of arc or [CE]:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel || v.kind == InputValue::Kind::Finish)
            return Step::cancelled();
        if (v.kind == InputValue::Kind::Keyword) {
            if (v.text == QLatin1String("CE") && m_count == 0) {
                m_centerMode = true;
                return Step::cont(InputKind::Point, QStringLiteral("Specify center:"));
            }
            return Step::cont(InputKind::Point, prompt());
        }
        if (v.kind != InputValue::Kind::Point)
            return Step::cont(InputKind::Point, prompt());

        m_points[m_count++] = v.point;
        ctx.setLastPoint(v.point);
        if (m_count < 3)
            return Step::cont(InputKind::Point, prompt());

        if (m_centerMode) {
            // center, start, end-direction: CCW from start toward the end ray.
            const Vec2d center = m_points[0];
            const double radius = center.distanceTo(m_points[1]);
            if (radius <= kGeomTol) {
                ctx.info(QStringLiteral("degenerate arc"));
                return Step::cancelled();
            }
            const double start = (m_points[1] - center).angle();
            const double end = (m_points[2] - center).angle();
            ctx.doc().beginTransaction(QStringLiteral("ARC"));
            ctx.doc().addEntity(std::make_unique<ArcEntity>(center, radius, start,
                                                            ccwSweep(start, end)));
            ctx.doc().commitTransaction();
            return Step::done();
        }

        const auto circle = circleFrom3Points(m_points[0], m_points[1], m_points[2]);
        if (!circle) {
            ctx.info(QStringLiteral("points are collinear — no arc created"));
            return Step::cancelled();
        }
        const double a1 = (m_points[0] - circle->center).angle();
        const double a2 = (m_points[1] - circle->center).angle();
        const double a3 = (m_points[2] - circle->center).angle();
        double start = a1, sweep = ccwSweep(a1, a3);
        if (!angleOnArc(a2, a1, sweep)) {
            start = a3;
            sweep = ccwSweep(a3, a1);
        }
        ctx.doc().beginTransaction(QStringLiteral("ARC"));
        ctx.doc().addEntity(
            std::make_unique<ArcEntity>(circle->center, circle->radius, start, sweep));
        ctx.doc().commitTransaction();
        return Step::done();
    }

    void previewAt(CommandContext&, const Vec2d& cursor, PrimitiveList& out) override
    {
        const auto pushLine = [&](const Vec2d& a, const Vec2d& b) {
            StrokePrimitive s;
            s.points = {a, b};
            out.strokes.push_back(std::move(s));
        };
        const auto pushArc = [&](const Vec2d& c, double r, double a0, double sweep) {
            if (r <= kGeomTol || sweep <= kGeomTol)
                return;
            StrokePrimitive s;
            flattenArc(c, r, a0, sweep, 0.0, s.points);
            out.strokes.push_back(std::move(s));
        };

        if (m_centerMode) {
            if (m_count == 1) { // center placed: radius rubber line
                pushLine(m_points[0], cursor);
            } else if (m_count == 2) { // start placed: live arc to cursor ray
                const Vec2d center = m_points[0];
                const double radius = center.distanceTo(m_points[1]);
                const double start = (m_points[1] - center).angle();
                const double end = (cursor - center).angle();
                pushLine(center, m_points[1]);
                pushLine(center, cursor);
                pushArc(center, radius, start, ccwSweep(start, end));
            }
            return;
        }
        if (m_count == 1) { // rubber chord
            pushLine(m_points[0], cursor);
        } else if (m_count == 2) { // live 3-point arc through the cursor
            pushLine(m_points[0], m_points[1]);
            if (const auto c = circleFrom3Points(m_points[0], m_points[1], cursor)) {
                const double a1 = (m_points[0] - c->center).angle();
                const double a2 = (m_points[1] - c->center).angle();
                const double a3 = (cursor - c->center).angle();
                double start = a1, sweep = ccwSweep(a1, a3);
                if (!angleOnArc(a2, a1, sweep)) {
                    start = a3;
                    sweep = ccwSweep(a3, a1);
                }
                pushArc(c->center, c->radius, start, sweep);
            }
        }
    }

private:
    QString prompt() const
    {
        if (m_centerMode) {
            switch (m_count) {
            case 0: return QStringLiteral("Specify center:");
            case 1: return QStringLiteral("Specify start point:");
            default: return QStringLiteral("Specify end point (CCW):");
            }
        }
        switch (m_count) {
        case 0: return QStringLiteral("Specify start point of arc or [CE]:");
        case 1: return QStringLiteral("Specify second point on arc:");
        default: return QStringLiteral("Specify end point of arc:");
        }
    }
    Vec2d m_points[3];
    int m_count = 0;
    bool m_centerMode = false;
};

// ---- ERASE -------------------------------------------------------------------

class EraseCommand : public Command {
public:
    const char* name() const override { return "ERASE"; }

    Step start(CommandContext& ctx) override
    {
        // Pickfirst: a pre-existing selection is consumed immediately.
        if (!ctx.selection().isEmpty()) {
            eraseIds(ctx, ctx.selection().ids());
            ctx.selection().clear();
            return Step::done();
        }
        return Step::cont(InputKind::EntitySet, QStringLiteral("Select objects:"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        switch (v.kind) {
        case InputValue::Kind::EntitySet:
            eraseIds(ctx, v.entitySet);
            return Step::done();
        case InputValue::Kind::EntityRef:
            m_picked.push_back(v.entityRef);
            return Step::cont(InputKind::EntitySet, QStringLiteral("Select objects:"));
        case InputValue::Kind::Finish:
            if (m_picked.empty())
                return Step::cancelled();
            eraseIds(ctx, m_picked);
            return Step::done();
        default:
            return Step::cancelled();
        }
    }

private:
    static void eraseIds(CommandContext& ctx, const std::vector<EntityId>& ids)
    {
        ctx.doc().beginTransaction(QStringLiteral("ERASE"));
        int n = 0, masked = 0;
        for (const EntityId id : ids) {
            // A masked object is DIM AND OUT OF REACH (M4): the mask is not a
            // rendering hint, so ERASE honours it like SELECT does.
            if (!ctx.mask().editable(id)) {
                ++masked;
                continue;
            }
            if (ctx.doc().removeEntity(id))
                ++n;
        }
        ctx.doc().commitTransaction();
        ctx.info(QStringLiteral("%1 erased").arg(n));
        if (masked > 0)
            ctx.info(QStringLiteral("%1 masked object(s) were not erased — QUERY UNMASK lifts the "
                                    "mask")
                         .arg(masked));
    }
    std::vector<EntityId> m_picked;
};

// ---- SELECT --------------------------------------------------------------------

// SELECT [id id ...] — replace the selection set by ids (Enter/no id =
// clear). The headless way to drive every pickfirst behavior: MINDIST's
// pre-selected pair, ERASE, the PropertiesPanel inspector in the GUI...
class SelectCommand : public Command {
public:
    const char* name() const override { return "SELECT"; }

    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::EntitySet,
                          QStringLiteral("Select entities (Enter to clear):"));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        switch (v.kind) {
        case InputValue::Kind::EntitySet:
            return apply(ctx, v.entitySet);
        case InputValue::Kind::EntityRef:
            return apply(ctx, {v.entityRef});
        case InputValue::Kind::Finish:
            ctx.selection().clear();
            ctx.info(QStringLiteral("selection cleared"));
            return Step::done();
        default:
            return Step::cancelled();
        }
    }

private:
    static Step apply(CommandContext& ctx, const std::vector<EntityId>& ids)
    {
        ctx.selection().clear();
        int missing = 0;
        for (const EntityId id : ids) {
            if (ctx.doc().entity(id))
                ctx.selection().add(id);
            else
                ++missing;
        }
        ctx.info(QStringLiteral("%1 entity(ies) selected")
                     .arg(ctx.selection().size()));
        if (missing > 0)
            ctx.info(QStringLiteral("%1 id(s) do not exist (ignored)")
                         .arg(missing));
        return Step::done();
    }
};

// ---- UNDO / REDO ---------------------------------------------------------------

// Safety valve shared by UNDO/REDO: a leaked OPEN transaction (a begin without
// commit/rollback somewhere) makes Document::undo()/redo() refuse silently —
// forever. Instead of doing nothing, roll the stray transaction back and tell
// the user, so undo comes back to life.
static void recoverLeakedTransaction(CommandContext& ctx)
{
    if (!ctx.doc().inTransaction())
        return;
    ctx.doc().rollbackTransaction();
    ctx.info(QStringLiteral(
        "an unfinished operation had left a transaction open — rolled it back"));
}

class UndoCommand : public Command {
public:
    const char* name() const override { return "UNDO"; }
    Step start(CommandContext& ctx) override
    {
        recoverLeakedTransaction(ctx);
        const QString name = ctx.doc().undo();
        ctx.info(name.isEmpty() ? QStringLiteral("nothing to undo")
                                : QStringLiteral("undid %1").arg(name));
        return Step::done();
    }
    Step onInput(CommandContext&, const InputValue&) override { return Step::done(); }
};

class RedoCommand : public Command {
public:
    const char* name() const override { return "REDO"; }
    Step start(CommandContext& ctx) override
    {
        recoverLeakedTransaction(ctx);
        const QString name = ctx.doc().redo();
        ctx.info(name.isEmpty() ? QStringLiteral("nothing to redo")
                                : QStringLiteral("redid %1").arg(name));
        return Step::done();
    }
    Step onInput(CommandContext&, const InputValue&) override { return Step::done(); }
};

// ---- ZOOM ----------------------------------------------------------------------

class ZoomCommand : public Command {
public:
    const char* name() const override { return "ZOOM"; }
    Step start(CommandContext&) override
    {
        return Step::cont(InputKind::Keyword,
                          QStringLiteral("Enter option [Extents/Window/Object] or first "
                                         "corner:"));
    }
    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        switch (m_st) {
        case St::Option:
            if (v.kind == InputValue::Kind::Keyword &&
                (v.text == QLatin1String("E") || v.text == QLatin1String("EXTENTS"))) {
                if (ctx.view())
                    ctx.view()->zoomExtents();
                return Step::done();
            }
            if (v.kind == InputValue::Kind::Keyword &&
                (v.text == QLatin1String("W") || v.text == QLatin1String("WINDOW"))) {
                m_st = St::Corner1;
                return Step::cont(InputKind::Point, QStringLiteral("First corner:"));
            }
            if (v.kind == InputValue::Kind::Keyword &&
                (v.text == QLatin1String("O") || v.text == QLatin1String("OBJECT"))) {
                // Centre on what is selected (AutoCAD ZOOM Object). This is
                // the agent's/pointer's "go to that object": the box is the
                // selection's own extents, inflated a little so the outline
                // is not glued to the window edge.
                BBox2d box;
                for (const EntityId id : ctx.selection().ids())
                    if (const Entity* e = ctx.doc().entity(id))
                        box.expand(ctx.doc().entityBounds(*e));
                if (!box.isValid()) {
                    ctx.info(QStringLiteral("ZOOM Object needs a selection (SELECT <ids> "
                                            "first, or click an object)"));
                    return Step::cancelled();
                }
                if (ctx.view())
                    ctx.view()->zoomWindow(
                        box.inflated(std::max(box.width(), box.height()) * 0.1));
                return Step::done();
            }
            if (v.kind == InputValue::Kind::Point) {
                // Picking a corner right away implies Window.
                m_a = v.point;
                m_st = St::Corner2;
                return Step::cont(InputKind::Point, QStringLiteral("Opposite corner:"));
            }
            if (v.kind == InputValue::Kind::Finish)
                return Step::cancelled();
            ctx.info(QStringLiteral("unknown zoom option"));
            return Step::cont(InputKind::Keyword,
                              QStringLiteral("Enter option [Extents/Window] or first corner:"));
        case St::Corner1:
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            m_a = v.point;
            m_st = St::Corner2;
            return Step::cont(InputKind::Point, QStringLiteral("Opposite corner:"));
        case St::Corner2: {
            if (v.kind != InputValue::Kind::Point)
                return Step::cancelled();
            BBox2d box;
            box.expand(m_a);
            box.expand(v.point);
            if (ctx.view())
                ctx.view()->zoomWindow(box);
            return Step::done();
        }
        }
        return Step::cancelled();
    }

private:
    enum class St { Option, Corner1, Corner2 };
    St m_st = St::Option;
    Vec2d m_a;
};

// ---- GRID ----------------------------------------------------------------------

// GRID            report the current grid spacing (mm)
// GRID <mm>       set it (0.001 .. 1000 mm), then repaint
//
// The grid is VIEW state (CanvasWidget), never a document property: it is not
// saved in the .vkd, it does not appear in the digest, and it does not move an
// unsaved-changes flag. The value is always millimetres, whatever the status
// bar's display unit, because that is what the canvas measures in.
class GridCommand : public Command {
public:
    const char* name() const override { return "GRID"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.view())
            return noView(ctx);
        m_current = ctx.view()->gridSpacingMm();
        return Step::cont(InputKind::Number,
                          QStringLiteral("Grid spacing in mm <%1>:")
                              .arg(m_current, 0, 'g', 6));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (v.kind == InputValue::Kind::Finish) {
            ctx.info(QStringLiteral("grid %1 mm").arg(m_current, 0, 'g', 6));
            return Step::done();
        }
        if (v.kind != InputValue::Kind::Number) {
            ctx.info(QStringLiteral("grid unchanged: a distance in mm is required"));
            return Step::cancelled();
        }
        const double mm = v.number;
        if (!(mm >= 0.001 && mm <= 1000.0)) {
            ctx.info(QStringLiteral("grid unchanged: %1 mm is outside 0.001 .. 1000 mm")
                         .arg(mm, 0, 'g', 6));
            return Step::cancelled();
        }
        ctx.view()->setGridSpacingMm(mm);
        ctx.info(QStringLiteral("grid %1 mm").arg(mm, 0, 'g', 6));
        return Step::done();
    }

private:
    double m_current = 0.0;

    static Step noView(CommandContext& ctx)
    {
        ctx.info(QStringLiteral("GRID drives the 2D canvas: no view is attached here "
                                "(headless CLI). Use the GUI or `connect exec`."));
        return Step::cancelled();
    }
};

// ---- SNAP ----------------------------------------------------------------------

// SNAP            report the object-snap state
// SNAP ON|OFF     turn it on or off
//
// Like GRID this is VIEW state: a drafting aid that decides WHERE a click lands,
// never what the document holds. It is a command because the E3 routing harness
// has to be able to say "click the pad's centre, exactly" — with object snap on,
// a click that lands 0.3 mm from a pad edge midpoint is moved onto it, and a
// measurement of the elbow geometry then measures the snap, not the gesture.
class SnapCommand : public Command {
public:
    const char* name() const override { return "SNAP"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.view())
            return noView(ctx);
        return Step::cont(InputKind::Text,
                          QStringLiteral("Object snap is %1 — [ON|OFF] <blank = keep>:")
                              .arg(onOff(ctx.view()->objectSnapEnabled())));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (!ctx.view())
            return noView(ctx);
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed().toUpper();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        if (text.isEmpty()) {
            ctx.info(QStringLiteral("object snap is %1")
                         .arg(onOff(ctx.view()->objectSnapEnabled())));
            return Step::done();
        }
        if (text != QLatin1String("ON") && text != QLatin1String("OFF") &&
            text != QLatin1String("TOGGLE")) {
            ctx.info(QStringLiteral("SNAP: '%1' is neither ON, OFF nor TOGGLE").arg(text));
            return Step::cancelled();
        }
        // TOGGLE is what Altium's Shift+E (cycle the object-snap modes) means here:
        // the keymap binds a GLOBAL action, so the command has to be able to flip the
        // state it is in instead of being told which state to enter.
        const bool on = text == QLatin1String("TOGGLE") ? !ctx.view()->objectSnapEnabled()
                                                       : text == QLatin1String("ON");
        ctx.view()->setObjectSnapEnabled(on);
        ctx.info(QStringLiteral("object snap %1").arg(onOff(on)));
        return Step::done();
    }

private:
    static QString onOff(bool on) { return on ? QStringLiteral("ON") : QStringLiteral("OFF"); }

    static Step noView(CommandContext& ctx)
    {
        ctx.info(QStringLiteral("SNAP drives the 2D canvas: no view is attached here "
                                "(headless CLI). Use the GUI or `connect exec`."));
        return Step::cancelled();
    }
};

// ---- GRIDSNAP ------------------------------------------------------------------

// GRIDSNAP            report the grid-snap state
// GRIDSNAP ON|OFF|TOGGLE
//
// PCB-A3 — the GRID SNAP toggle (status bar button, F7). Like GRID and SNAP this
// is VIEW state: it decides where a drag LANDS, never what the document holds.
// It exists as a command because the drag proof has to switch the grid on and off
// headlessly: "the gesture respects the toggle" is only measurable if a driver can
// flip the toggle. Nothing here is new behaviour — it is the same flag the button
// and F7 set (MainWindow binds them to CanvasWidget::setGridSnap).
class GridsnapCommand : public Command {
public:
    const char* name() const override { return "GRIDSNAP"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.view())
            return noView(ctx);
        return Step::cont(InputKind::Text,
                          QStringLiteral("Grid snap is %1 — [ON|OFF|TOGGLE] <blank = keep>:")
                              .arg(onOff(ctx.view()->gridSnapEnabled())));
    }

    Step onInput(CommandContext& ctx, const InputValue& v) override
    {
        if (v.kind == InputValue::Kind::Cancel)
            return Step::cancelled();
        if (!ctx.view())
            return noView(ctx);
        QString text;
        if (v.kind == InputValue::Kind::Text)
            text = v.text.trimmed().toUpper();
        else if (v.kind != InputValue::Kind::Finish)
            return Step::cancelled();
        if (text.isEmpty()) {
            ctx.info(QStringLiteral("grid snap is %1").arg(onOff(ctx.view()->gridSnapEnabled())));
            return Step::done();
        }
        if (text != QLatin1String("ON") && text != QLatin1String("OFF")
            && text != QLatin1String("TOGGLE")) {
            ctx.info(QStringLiteral("GRIDSNAP: '%1' is neither ON, OFF nor TOGGLE").arg(text));
            return Step::cancelled();
        }
        const bool on = text == QLatin1String("TOGGLE") ? !ctx.view()->gridSnapEnabled()
                                                       : text == QLatin1String("ON");
        if (!ctx.view()->setGridSnapEnabled(on)) {
            noView(ctx);
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("grid snap %1").arg(onOff(on)));
        return Step::done();
    }

private:
    static QString onOff(bool on) { return on ? QStringLiteral("ON") : QStringLiteral("OFF"); }

    static Step noView(CommandContext& ctx)
    {
        ctx.info(QStringLiteral("GRIDSNAP drives the 2D canvas: no view is attached here "
                                "(headless CLI). Use the GUI or `connect exec`."));
        return Step::cancelled();
    }
};

// PASSERELLE (t_7076f11d) — the « Passerelle » agent dock, reachable in ONE
// action from the command bar exactly like from the status-bar button and
// View ▸ Passerelle (same slot: MainWindow::showPasserelleDock). A dock is a
// VIEW: the command asks the ViewHook to bring it forward and never touches the
// document (no transaction, no undo step). Headless (CLI, unit test) the refusal
// is NAMED — `ok:true` must never describe a dock nobody can see.
class PasserelleCommand : public Command {
public:
    const char* name() const override { return "PASSERELLE"; }

    Step start(CommandContext& ctx) override
    {
        if (!ctx.view() || !ctx.view()->showDock(QStringLiteral("passerelle"))) {
            ctx.info(QStringLiteral("PASSERELLE drives the window dock: no window is attached "
                                    "here (headless CLI). Use the GUI, View ▸ Passerelle or "
                                    "Ctrl+Shift+P."));
            return Step::cancelled();
        }
        ctx.info(QStringLiteral("Passerelle dock raised"));
        return Step::done();
    }

    Step onInput(CommandContext&, const InputValue&) override { return Step::done(); }
};

template <typename T>
std::unique_ptr<Command> make()
{
    return std::make_unique<T>();
}

} // namespace

void registerBuiltinCommands(CommandProcessor& p)
{
    p.registerCommand(&make<LineCommand>, {QStringLiteral("L")});
    p.registerCommand(&make<CircleCommand>, {QStringLiteral("C")});
    p.registerCommand(&make<ArcCommand>, {QStringLiteral("A")});
    p.registerCommand(&make<EraseCommand>, {QStringLiteral("E"), QStringLiteral("DEL")});
    p.registerCommand(&make<SelectCommand>, {QStringLiteral("SEL")});
    p.registerCommand(&make<UndoCommand>, {QStringLiteral("U")});
    p.registerCommand(&make<RedoCommand>);
    p.registerCommand(&make<GridCommand>);
    p.registerCommand(&make<GridsnapCommand>);
    p.registerCommand(&make<PasserelleCommand>);
    p.registerCommand(&make<SnapCommand>);
    p.registerCommand(&make<ZoomCommand>, {QStringLiteral("Z")});
    registerDrawCommands2(p);
    registerLayerCommands(p);
    registerModifyCommands(p);
    registerClipboardCommands(p);
    registerEditCommands(p);
    registerAnnotateCommands(p);
    registerBlockCommands(p);
    registerArrayNoteCommands(p);
    registerLayoutCommands(p);
    registerSolidCommands(p);
    registerSolidFinishCommands(p);
    registerMeasureCommands(p);
    registerCamCommands(p);
    registerGearCommands(p);
    registerAssemblyCommands(p);
    registerPattern3DCommands(p);
    registerParamCommands(p);
    registerSketchCommands(p);
    registerInspectCommands(p);
    registerDescribeCommands(p);
    registerSchCommands(p);
    registerPcbCommands(p);
    registerImportLibCommands(p);
    registerPcb3dCommand(p);
    registerKeymapCommands(p);
    registerCrossSelectCommands(p);
    registerArrangeCommands(p);
    registerQueryCommands(p);
    registerPcbInspectCommands(p);
    registerPcbRatsnestCommands(p);
    registerPcbActiveRouteCommands(p);
    registerConstraintCommands(p);
    registerFeatEditCommands(p);
    registerSubShapeOpCommands(p);
}

} // namespace viki
