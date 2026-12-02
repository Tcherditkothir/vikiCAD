#include "pcb/Footprint3d.h"

#include <cmath>
#include <memory>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <Bnd_Box.hxx>
#include <BRepBndLib.hxx>
#include <TopoDS_Shape.hxx>

#include "doc/Document.h"
#include "io/StepIo.h"
#include "pcb/FootprintLib.h"
#include "pcb/Placement3d.h"
#include "solid/SolidEntity.h"

// See pcb/Footprint3d.h for the contract. Two properties make this code worth
// trusting, and both are asserted in tests/test_footprint3d.cpp:
//
//   * THE PLACEMENT IS ONE COMPOSITION, written once — pcb/Placement3d.h, which
//     LIB-8's board composition also calls. Neither is re-derived per call site,
//     so the measured box and the placed solid cannot disagree.
//   * A BODY IS REPLACED, NOT ACCUMULATED. Placing twice for the same component
//     removes the previous `pcb.body3d` solids first, inside ONE transaction: the
//     command is idempotent and one UNDO takes the whole thing back.
namespace viki {
namespace pcb {
namespace {

using Placement3d = viki::pcb::Placement3d;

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
    const Placement3d modelM = modelPlacement(entry.model);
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
                // The bottom side gets the measured half-turn about X
                // (pcb/Placement3d.h): the part is turned OVER onto the far
                // side, which is what its pads say it is.
                const bool bottom = c.altiumLayer == 32;
                const Placement3d boardM = componentPlacement(c.origin, c.rotationDeg, bottom);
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
                if (bottom) {
                    p.mirrored = true;
                    r.warnings << QStringLiteral("%1 sits on the bottom side: the body got the "
                                                 "measured half-turn about X (pcb/Placement3d.h) "
                                                 "and hangs below the board's top face, as its "
                                                 "pads do")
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
