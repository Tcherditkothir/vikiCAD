#include "pcb/Footprint3d.h"

#include <cmath>
#include <memory>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <Bnd_Box.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_GTransform.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Trsf.hxx>

#include "doc/Document.h"
#include "io/StepIo.h"
#include "pcb/FootprintLib.h"
#include "solid/SolidEntity.h"

// See pcb/Footprint3d.h for the contract. Two properties make this code worth
// trusting, and both are asserted in tests/test_footprint3d.cpp:
//
//   * THE PLACEMENT IS ONE COMPOSITION, written once. A model is transformed
//     into the footprint frame by M_fp = T(offset) · Rz · Ry · Rx · S, and a
//     component's body by M_board = T(origin) · Rz(rotation) · M_fp. Neither is
//     re-derived per call site, so the measured box and the placed solid cannot
//     disagree.
//   * A BODY IS REPLACED, NOT ACCUMULATED. Placing twice for the same component
//     removes the previous `pcb.body3d` solids first, inside ONE transaction: the
//     command is idempotent and one UNDO takes the whole thing back.
namespace viki {
namespace pcb {
namespace {

// A 3x4 affine matrix, column-vector convention: p' = L·p + t. Rolled by hand
// because the composition is the whole point here and OCCT's gp_Trsf refuses a
// non-uniform scale (a STEP model scaled 1/1/0.9 is legal, and the bbox of it is
// exactly what a height check has to measure).
struct M4 {
    double l[3][3] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    double t[3] = {0.0, 0.0, 0.0};
};

M4 compose(const M4& a, const M4& b) // a ∘ b: b first, then a
{
    M4 r;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            double sum = 0.0;
            for (int k = 0; k < 3; ++k)
                sum += a.l[i][k] * b.l[k][j];
            r.l[i][j] = sum;
        }
        double sum = a.t[i];
        for (int k = 0; k < 3; ++k)
            sum += a.l[i][k] * b.t[k];
        r.t[i] = sum;
    }
    return r;
}

M4 translation(double x, double y, double z)
{
    M4 m;
    m.t[0] = x;
    m.t[1] = y;
    m.t[2] = z;
    return m;
}

M4 scaling(double sx, double sy, double sz)
{
    M4 m;
    m.l[0][0] = sx;
    m.l[1][1] = sy;
    m.l[2][2] = sz;
    return m;
}

M4 rotationX(double deg)
{
    const double a = deg * M_PI / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    M4 m;
    m.l[1][1] = c;
    m.l[1][2] = -s;
    m.l[2][1] = s;
    m.l[2][2] = c;
    return m;
}

M4 rotationY(double deg)
{
    const double a = deg * M_PI / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    M4 m;
    m.l[0][0] = c;
    m.l[0][2] = s;
    m.l[2][0] = -s;
    m.l[2][2] = c;
    return m;
}

M4 rotationZ(double deg)
{
    const double a = deg * M_PI / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    M4 m;
    m.l[0][0] = c;
    m.l[0][1] = -s;
    m.l[1][0] = s;
    m.l[1][1] = c;
    return m;
}

// The model's own placement in the FOOTPRINT's frame: scale, then rotation
// (Rz·Ry·Rx — X applied first, the order KiCad's viewer uses and the one
// Altium's ROTX/ROTY/ROTZ states), then offset.
M4 modelPlacement(const FootprintModelRef& m)
{
    M4 r = rotationZ(m.rotateZ);
    r = compose(r, rotationY(m.rotateY));
    r = compose(r, rotationX(m.rotateX));
    r = compose(r, scaling(m.scaleX, m.scaleY, m.scaleZ));
    return compose(translation(m.offsetX, m.offsetY, m.offsetZ), r);
}

// The board placement of a component: its origin and its rotation, in the
// document's own counter-clockwise degrees (the convention FOOTPRINT writes into
// Components6). A part on the bottom side is placed WITHOUT a flip and the fact
// is named: the mirror convention is not measured yet, and inventing one would
// be a silent correction.
M4 componentPlacement(const Vec2d& origin, double rotationDeg)
{
    return compose(translation(origin.x, origin.y, 0.0), rotationZ(rotationDeg));
}

TopoDS_Shape transformed(const TopoDS_Shape& shape, const M4& m)
{
    const double det = m.l[0][0] * (m.l[1][1] * m.l[2][2] - m.l[1][2] * m.l[2][1])
                     - m.l[0][1] * (m.l[1][0] * m.l[2][2] - m.l[1][2] * m.l[2][0])
                     + m.l[0][2] * (m.l[1][0] * m.l[2][1] - m.l[1][1] * m.l[2][0]);
    (void)det;
    // Uniform scale (the common case) is a similarity, and gp_Trsf states it
    // exactly; a per-axis scale is not, and only gp_GTrsf can carry it.
    const double sx = std::sqrt(m.l[0][0] * m.l[0][0] + m.l[1][0] * m.l[1][0] + m.l[2][0] * m.l[2][0]);
    const double sy = std::sqrt(m.l[0][1] * m.l[0][1] + m.l[1][1] * m.l[1][1] + m.l[2][1] * m.l[2][1]);
    const double sz = std::sqrt(m.l[0][2] * m.l[0][2] + m.l[1][2] * m.l[1][2] + m.l[2][2] * m.l[2][2]);
    const bool uniform = std::abs(sx - sy) < 1e-12 && std::abs(sy - sz) < 1e-12;
    if (uniform) {
        gp_Trsf t;
        t.SetValues(m.l[0][0], m.l[0][1], m.l[0][2], m.t[0],
                    m.l[1][0], m.l[1][1], m.l[1][2], m.t[1],
                    m.l[2][0], m.l[2][1], m.l[2][2], m.t[2]);
        return BRepBuilderAPI_Transform(shape, t, Standard_True).Shape();
    }
    gp_GTrsf g;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j)
            g.SetValue(i + 1, j + 1, m.l[i][j]);
        g.SetValue(i + 1, 4, m.t[i]);
    }
    return BRepBuilderAPI_GTransform(shape, g, Standard_True).Shape();
}

void addToBox(Bnd_Box& box, const TopoDS_Shape& shape)
{
    BRepBndLib::Add(shape, box);
}

bool boxNumbers(const Bnd_Box& box, FootprintModelBox& out)
{
    if (box.IsVoid())
        return false;
    double xmin = 0.0, ymin = 0.0, zmin = 0.0, xmax = 0.0, ymax = 0.0, zmax = 0.0;
    box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
    out.valid = true;
    out.xMin = xmin;
    out.yMin = ymin;
    out.zMin = zmin;
    out.xMax = xmax;
    out.yMax = ymax;
    out.zMax = zmax;
    return true;
}

// The model's solids, as the STEP reader produced them (a `SolidEntity` is the
// document's one home for OCCT geometry).
std::vector<const SolidEntity*> modelSolids(const Document& model)
{
    std::vector<const SolidEntity*> solids;
    for (const EntityId id : model.drawOrder())
        if (const auto* s = dynamic_cast<const SolidEntity*>(model.entity(id)))
            if (!s->shape().IsNull())
                solids.push_back(s);
    return solids;
}

// The components of the document whose Components6 PATTERN names `name`.
struct ComponentRow {
    QString designator;
    Vec2d origin;
    double rotationDeg = 0.0;
    int altiumLayer = 0;
};

std::vector<ComponentRow> componentsUsing(const Document& doc, const QString& name)
{
    std::vector<ComponentRow> out;
    if (!doc.hasPcbComponents())
        return out;
    const QJsonArray rows = doc.pcbComponents().value(QStringLiteral("components")).toArray();
    for (const QJsonValue& v : rows) {
        const QJsonObject row = v.toObject();
        if (row.value(QStringLiteral("pattern")).toString().compare(name, Qt::CaseInsensitive) != 0)
            continue;
        ComponentRow c;
        c.designator = row.value(QStringLiteral("designator")).toString();
        c.origin = Vec2d{row.value(QStringLiteral("x")).toDouble(),
                         row.value(QStringLiteral("y")).toDouble()};
        c.rotationDeg = row.value(QStringLiteral("rotation")).toDouble();
        c.altiumLayer = row.value(QStringLiteral("altiumLayer")).toInt(0);
        if (!c.designator.isEmpty())
            out.push_back(c);
    }
    return out;
}

// Every body already placed for `designator` — what a second run replaces.
std::vector<EntityId> existingBodies(const Document& doc, const QString& designator)
{
    std::vector<EntityId> ids;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.body3d")).toString().isEmpty())
            continue;
        if (x.value(QStringLiteral("pcb.comp")).toString() != designator)
            continue;
        ids.push_back(id);
    }
    return ids;
}

} // namespace

FootprintModelReport loadFootprintModel(Document* doc, const FootprintEntry& entry,
                                        double toleranceMm)
{
    FootprintModelReport r;
    r.toleranceMm = toleranceMm;
    r.statedHeightMm = entry.heightMm;
    r.path = entry.model.path;

    if (!entry.model.stated()) {
        // THE NORMAL CASE, not a failure: most libraries state no 3D body.
        r.error = QStringLiteral("footprint '%1' states no 3D model — the footprint stays usable "
                                 "(FOOTPRINT pours it, FOOTLIB lists it) and there is no body to "
                                 "place").arg(entry.name);
        return r;
    }
    r.stated = true;

    QString resolved;
    QString why;
    if (!resolveFootprintModel(entry, resolved, &why)) {
        r.error = why;
        return r;
    }
    r.resolvedPath = resolved;
    const QFileInfo info(resolved);
    if (!info.exists() || !info.isFile()) {
        r.error = QStringLiteral("the model file '%1' (from the reference '%2') does not exist")
                      .arg(resolved, entry.model.path);
        return r;
    }
    r.bytes = info.size();

    std::unique_ptr<Document> model;
    const StepResult step = importStep(resolved, model);
    if (!step.ok || !model) {
        r.error = QStringLiteral("the model file '%1' does not read as STEP: %2")
                      .arg(resolved, step.error.isEmpty() ? QStringLiteral("(no reason stated)")
                                                          : step.error);
        return r;
    }
    r.notes = step.notes;
    const std::vector<const SolidEntity*> solids = modelSolids(*model);
    r.solids = int(solids.size());
    if (solids.empty()) {
        r.error = QStringLiteral("the model file '%1' read as STEP but carries no solid")
                      .arg(resolved);
        return r;
    }

    // ------------------------- the model, in the footprint's own frame
    const M4 modelM = modelPlacement(entry.model);
    std::vector<TopoDS_Shape> placedShapes;
    placedShapes.reserve(solids.size());
    Bnd_Box modelBox;
    for (const SolidEntity* s : solids) {
        const TopoDS_Shape shape = transformed(s->shape(), modelM);
        if (shape.IsNull())
            continue;
        addToBox(modelBox, shape);
        placedShapes.push_back(shape);
    }
    if (placedShapes.empty() || !boxNumbers(modelBox, r.modelBox)) {
        r.error = QStringLiteral("the model file '%1' produced no measurable box").arg(resolved);
        return r;
    }
    r.modelHeightMm = r.modelBox.height();

    // ------------------------- the height, confronted to what the footprint says
    if (r.statedHeightMm > 0.0) {
        r.heightDeltaMm = r.modelHeightMm - r.statedHeightMm;
        r.heightAgrees = std::abs(r.heightDeltaMm) <= toleranceMm;
        if (!r.heightAgrees) {
            r.warnings << QStringLiteral("height: the footprint declares %1 mm and the model "
                                         "measures %2 mm — delta %3 mm, beyond the %4 mm "
                                         "tolerance: SIGNALLED, not corrected")
                              .arg(r.statedHeightMm, 0, 'f', 3)
                              .arg(r.modelHeightMm, 0, 'f', 3)
                              .arg(r.heightDeltaMm, 0, 'f', 3)
                              .arg(toleranceMm, 0, 'f', 3);
        }
    } else {
        r.warnings << QStringLiteral("height: the footprint declares none — there is nothing to "
                                     "confront the model's %1 mm to")
                          .arg(r.modelHeightMm, 0, 'f', 3);
    }
    if (std::abs(entry.model.rotate2d) > 1e-9) {
        r.warnings << QStringLiteral("the Altium record states a planar MODEL.2D.ROTATION of %1 "
                                     "deg beside ROTX/ROTY/ROTZ; the native reference carries it as "
                                     "provenance and the placement applies ROTZ only — named, not "
                                     "folded in on a guess")
                          .arg(entry.model.rotate2d, 0, 'f', 3);
    }

    // ------------------------- the bodies, for every component that names this pattern
    if (doc) {
        const std::vector<ComponentRow> components = componentsUsing(*doc, entry.name);
        if (!doc->hasPcbComponents()) {
            r.warnings << QStringLiteral("the document carries no Components6 table: no component "
                                         "can name this footprint, so nothing was placed");
        } else if (components.empty()) {
            r.warnings << QStringLiteral("no component of this document states PATTERN '%1': the "
                                         "model was measured, nothing was placed")
                              .arg(entry.name);
        }
        if (!components.empty()) {
            TransactionScope tx(*doc, QStringLiteral("FOOTPRINT3D"));
            for (const ComponentRow& c : components) {
                const M4 boardM = componentPlacement(c.origin, c.rotationDeg);
                FootprintBodyPlacement p;
                p.designator = c.designator;
                p.origin = c.origin;
                p.rotationDeg = c.rotationDeg;
                p.altiumLayer = c.altiumLayer;
                // A body of the same component is REPLACED, never doubled.
                for (const EntityId id : existingBodies(*doc, c.designator)) {
                    if (doc->removeEntity(id))
                        ++r.entitiesRemoved;
                }
                Bnd_Box worldBox;
                for (const TopoDS_Shape& shape : placedShapes) {
                    const TopoDS_Shape inPlace = transformed(shape, boardM);
                    if (inPlace.IsNull())
                        continue;
                    addToBox(worldBox, inPlace);
                    auto solid = std::make_unique<SolidEntity>(inPlace);
                    solid->component = c.designator;
                    solid->setExtraValue(QStringLiteral("pcb.body3d"), r.resolvedPath);
                    solid->setExtraValue(QStringLiteral("pcb.comp"), c.designator);
                    solid->setExtraValue(QStringLiteral("pcb.model"), entry.model.path);
                    doc->addEntity(std::move(solid));
                    ++p.solids;
                    ++r.entitiesAdded;
                }
                boxNumbers(worldBox, p.worldBox);
                if (c.altiumLayer == 32) {
                    p.mirrored = false;
                    r.warnings << QStringLiteral("%1 sits on the bottom side: the body is placed "
                                                 "with its origin and rotation but WITHOUT the "
                                                 "flip — the mirror convention is not measured yet "
                                                 "and is not invented here")
                                      .arg(c.designator);
                }
                r.placements.push_back(p);
            }
            tx.commit();
            r.placed = r.entitiesAdded > 0;
        }
    }

    r.ok = true;
    return r;
}

} // namespace pcb
} // namespace viki
