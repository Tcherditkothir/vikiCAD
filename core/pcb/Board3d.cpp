#include "pcb/Board3d.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

#include <Bnd_Box.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>
#include <gp_Pnt.hxx>
#include <gp_Vec.hxx>

#include "doc/Document.h"
#include "io/StepIo.h"
#include "pcb/FootprintLib.h"
#include "pcb/Placement3d.h"
#include "solid/SolidEntity.h"

// See pcb/Board3d.h for the contract. The shape of the code follows the two
// things a wrong answer would look like:
//
//   * A SUBSTRATE THAT IS NOT THE BOARD. Built from the document's own outline
//     ring (Board6), extruded straight down; the ring's area by the shoelace
//     formula and the prism's volume by OCCT must agree (both reported), so a
//     face that failed to close is caught by arithmetic instead of by eye.
//   * A BODY IN THE WRONG PLACE. Every placed body's box is measured in the
//     board frame and confronted to the substrate's plane: a top-side body whose
//     zMin is below 0 (or a bottom-side body whose zMax is above 0) would run
//     INTO the board, and is named with the depth. A body that floats clear is
//     named too — both are facts the composition refuses to hide.
namespace viki {
namespace pcb {
namespace {

constexpr double kContactMm = 1e-3; // "in contact" band: 1 um
constexpr uint32_t kSubstrateRgb = 0x1F6B3F; // board green
constexpr uint32_t kBodyRgb = 0x8A8F98;      // part grey
constexpr const char* kDefaultThicknessSource = "default 1.600 mm (the board states no stack)";
constexpr double kDefaultThicknessMm = 1.6;

bool boxOf(const TopoDS_Shape& shape, FootprintModelBox& out)
{
    if (shape.IsNull())
        return false;
    Bnd_Box box;
    BRepBndLib::Add(shape, box);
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

double volumeOf(const TopoDS_Shape& shape)
{
    if (shape.IsNull())
        return 0.0;
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props);
    return std::abs(props.Mass());
}

// The substrate: the outline ring, as a face on z = 0, extruded DOWN by the
// board's thickness. The top face stays on z = 0 — the plane the 2D view draws,
// so a top-side body stands on the document exactly where it is drawn.
bool extrudeSubstrate(const std::vector<Vec2d>& ring, double thicknessMm, TopoDS_Shape& out,
                      QString& error)
{
    try {
        BRepBuilderAPI_MakePolygon poly;
        for (const Vec2d& p : ring)
            poly.Add(gp_Pnt(p.x, p.y, 0.0));
        poly.Close();
        if (!poly.IsDone()) {
            error = QStringLiteral("the outline ring does not close into a wire (%1 vertices)")
                        .arg(ring.size());
            return false;
        }
        BRepBuilderAPI_MakeFace face(poly.Wire());
        if (!face.IsDone()) {
            error = QStringLiteral("the outline ring does not bound a planar face (it may "
                                   "cross itself)");
            return false;
        }
        BRepPrimAPI_MakePrism prism(face.Face(), gp_Vec(0.0, 0.0, -thicknessMm));
        if (!prism.IsDone()) {
            error = QStringLiteral("the outline face does not extrude by %1 mm")
                        .arg(thicknessMm, 0, 'f', 6);
            return false;
        }
        out = prism.Shape();
    } catch (const Standard_Failure& f) {
        error = QStringLiteral("OpenCASCADE refused the substrate: %1")
                    .arg(QString::fromUtf8(f.GetMessageString()));
        return false;
    }
    if (volumeOf(out) <= 1e-9) {
        error = QStringLiteral("the extruded substrate encloses no volume (thickness %1 mm)")
                    .arg(thicknessMm, 0, 'f', 6);
        return false;
    }
    return true;
}

// A model loaded ONCE per expanded path: fifty components of one pattern share
// one STEP read, and the same box, so a measurement is repeated per component
// while the file is parsed once.
struct LoadedModel {
    bool ok = false;
    QString error;
    QString resolvedPath;
    std::vector<TopoDS_Shape> solids; // footprint frame (the model's own placement applied)
    FootprintModelBox box;
    int notes = 0;
    qint64 bytes = 0;
};

bool loadModelGeometry(const FootprintEntry& entry, LoadedModel& out)
{
    if (!entry.model.stated()) {
        out.error = QStringLiteral("footprint '%1' states no 3D model").arg(entry.name);
        return false;
    }
    QString resolved;
    QString why;
    if (!resolveFootprintModel(entry, resolved, &why)) {
        out.error = why;
        return false;
    }
    out.resolvedPath = resolved;
    const QFileInfo info(resolved);
    if (!info.exists() || !info.isFile()) {
        out.error = QStringLiteral("the model file '%1' (from the reference '%2') does not exist")
                        .arg(resolved, entry.model.path);
        return false;
    }
    out.bytes = info.size();
    std::unique_ptr<Document> model;
    const StepResult step = importStep(resolved, model);
    if (!step.ok || !model) {
        out.error = QStringLiteral("the model file '%1' does not read as STEP: %2")
                        .arg(resolved, step.error.isEmpty() ? QStringLiteral("(no reason stated)")
                                                            : step.error);
        return false;
    }
    out.notes = step.notes;
    const Placement3d m = modelPlacement(entry.model);
    for (const EntityId id : model->drawOrder()) {
        const auto* s = dynamic_cast<const SolidEntity*>(model->entity(id));
        if (!s || s->shape().IsNull())
            continue;
        const TopoDS_Shape shape = transformed(s->shape(), m);
        if (shape.IsNull())
            continue;
        out.solids.push_back(shape);
        Bnd_Box box;
        BRepBndLib::Add(shape, box);
    }
    if (out.solids.empty()) {
        out.error = QStringLiteral("the model file '%1' read as STEP but carries no solid")
                        .arg(resolved);
        return false;
    }
    // The footprint-frame box, as one union of the model solids — the extent a
    // reader can confront to the footprint's declared height.
    Bnd_Box unionBox;
    for (const TopoDS_Shape& s : out.solids)
        BRepBndLib::Add(s, unionBox);
    if (!unionBox.IsVoid()) {
        double xmin = 0.0, ymin = 0.0, zmin = 0.0, xmax = 0.0, ymax = 0.0, zmax = 0.0;
        unionBox.Get(xmin, ymin, zmin, xmax, ymax, zmax);
        out.box.valid = true;
        out.box.xMin = xmin;
        out.box.yMin = ymin;
        out.box.zMin = zmin;
        out.box.xMax = xmax;
        out.box.yMax = ymax;
        out.box.zMax = zmax;
    }
    out.ok = true;
    return true;
}

} // namespace

Board3dReport buildBoard3d(const Document& doc, const Board3dOptions& options,
                           std::unique_ptr<Document>* assembly)
{
    Board3dReport r;

    // ------------------------------------------------------------- the contour
    if (!doc.hasPcbBoard()) {
        r.error = QStringLiteral("this document states no board outline: a board imported before "
                                 "LIB-8 carries none, and PCB3D refuses to invent a rectangle — "
                                 "re-import the .PcbDoc (its Board6 stream holds the contour)");
        return r;
    }
    const QJsonObject board = doc.pcbBoard();
    const QJsonObject outline = board.value(QStringLiteral("outline")).toObject();
    r.outlineSource = QStringLiteral("pcb_board");
    const QString storedSource = outline.value(QStringLiteral("source")).toString();
    if (!storedSource.isEmpty())
        r.outlineSource += QStringLiteral(" (from %1)").arg(storedSource);
    r.outlineLayer = outline.value(QStringLiteral("layer")).toString();
    r.outlineArcs = outline.value(QStringLiteral("arcs")).toInt();
    std::vector<Vec2d> ring;
    for (const QJsonValue& v : outline.value(QStringLiteral("vertices")).toArray()) {
        const QJsonArray a = v.toArray();
        if (a.size() != 2)
            continue;
        ring.push_back(Vec2d{a.at(0).toDouble(), a.at(1).toDouble()});
    }
    if (ring.size() < 3) {
        r.error = QStringLiteral("the board outline carries %1 vertex/vertices — a substrate needs "
                                 "at least 3").arg(ring.size());
        return r;
    }
    r.hasOutline = true;
    r.outlineVertices = int(ring.size());

    // The ring is the truth; the stored area/bbox are a summary. Recompute both
    // and say so when they disagree — a summary that lies is worse than none.
    double twice = 0.0;
    double xMin = ring.front().x, xMax = ring.front().x;
    double yMin = ring.front().y, yMax = ring.front().y;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Vec2d& a = ring[i];
        const Vec2d& b = ring[(i + 1) % ring.size()];
        twice += a.x * b.y - b.x * a.y;
        xMin = std::min(xMin, a.x);
        xMax = std::max(xMax, a.x);
        yMin = std::min(yMin, a.y);
        yMax = std::max(yMax, a.y);
    }
    r.outlineAreaMm2 = std::abs(twice) * 0.5;
    r.outlineBox.valid = true;
    r.outlineBox.xMin = xMin;
    r.outlineBox.xMax = xMax;
    r.outlineBox.yMin = yMin;
    r.outlineBox.yMax = yMax;
    r.outlineBox.zMin = r.outlineBox.zMax = 0.0;
    const double storedArea = outline.value(QStringLiteral("area")).toDouble(0.0);
    if (storedArea > 0.0 && std::abs(storedArea - r.outlineAreaMm2) > 1e-6)
        r.warnings << QStringLiteral("the stored outline area is %1 mm2 and the ring measures "
                                     "%2 mm2 — the ring is used")
                          .arg(storedArea, 0, 'f', 4)
                          .arg(r.outlineAreaMm2, 0, 'f', 4);
    if (r.outlineAreaMm2 <= 1e-9) {
        r.error = QStringLiteral("the board outline encloses no area (%1 vertices)")
                      .arg(ring.size());
        return r;
    }

    // ----------------------------------------------------------- the thickness
    const QJsonObject stack = board.value(QStringLiteral("stack")).toObject();
    r.stackThicknessMm = stack.value(QStringLiteral("thickness")).toDouble(0.0);
    for (const QJsonValue& v : stack.value(QStringLiteral("layers")).toArray()) {
        const QJsonObject l = v.toObject();
        r.stackLines << QStringLiteral("%1 — %2 %3 mm%4")
                            .arg(l.value(QStringLiteral("name")).toString(),
                                 l.value(QStringLiteral("kind")).toString())
                            .arg(l.value(QStringLiteral("height")).toDouble(), 0, 'f', 6)
                            .arg(l.value(QStringLiteral("material")).toString().isEmpty()
                                     ? QString()
                                     : QStringLiteral(" (%1)").arg(
                                           l.value(QStringLiteral("material")).toString()));
    }
    if (options.thicknessMm > 0.0) {
        r.thicknessMm = options.thicknessMm;
        r.thicknessSource = QStringLiteral("THICK %1 mm (stated by the session)")
                                .arg(options.thicknessMm, 0, 'f', 6);
        if (r.stackThicknessMm > 0.0 && std::abs(r.stackThicknessMm - options.thicknessMm) > 1e-9)
            r.warnings << QStringLiteral("the board's own stack states %1 mm and the session "
                                         "stated %2 mm — the session wins, and the difference is "
                                         "named here")
                              .arg(r.stackThicknessMm, 0, 'f', 6)
                              .arg(options.thicknessMm, 0, 'f', 6);
    } else if (r.stackThicknessMm > 0.0) {
        r.thicknessMm = r.stackThicknessMm;
        r.thicknessSource = QStringLiteral("the board's own stack (%1 physical layer(s))")
                                .arg(r.stackLines.size());
    } else {
        r.thicknessMm = kDefaultThicknessMm;
        r.thicknessSource = QString::fromLatin1(kDefaultThicknessSource);
    }

    // ------------------------------------------------------------- the substrate
    TopoDS_Shape substrate;
    QString substrateError;
    if (!extrudeSubstrate(ring, r.thicknessMm, substrate, substrateError)) {
        r.error = substrateError;
        return r;
    }
    r.substrateVolumeMm3 = volumeOf(substrate);
    r.expectedVolumeMm3 = r.outlineAreaMm2 * r.thicknessMm;
    boxOf(substrate, r.substrateBox);
    if (std::abs(r.substrateVolumeMm3 - r.expectedVolumeMm3) > 1e-3 * std::max(1.0, r.expectedVolumeMm3))
        r.warnings << QStringLiteral("the substrate's measured volume is %1 mm3 and area x "
                                     "thickness gives %2 mm3 — the difference is larger than "
                                     "0.1 percent and is named, not smoothed")
                          .arg(r.substrateVolumeMm3, 0, 'f', 4)
                          .arg(r.expectedVolumeMm3, 0, 'f', 4);

    // ------------------------------------------------------------- the components
    std::unique_ptr<Document> own;
    Document* asmDoc = nullptr;
    if (assembly) {
        if (!*assembly)
            *assembly = std::make_unique<Document>();
        asmDoc = assembly->get();
    } else {
        own = std::make_unique<Document>();
        asmDoc = own.get();
    }
    TransactionScope tx(*asmDoc, QStringLiteral("PCB3D"));
    {
        auto solid = std::make_unique<SolidEntity>(substrate);
        solid->component = QStringLiteral("BOARD");
        ColorSpec c;
        c.byLayer = false;
        c.rgb = kSubstrateRgb;
        solid->setColor(c);
        solid->setExtraValue(QStringLiteral("pcb.board3d"), QStringLiteral("substrate"));
        solid->setExtraValue(QStringLiteral("pcb.thickness"), r.thicknessMm);
        asmDoc->addEntity(std::move(solid));
    }

    Bnd_Box assemblyBox;
    BRepBndLib::Add(substrate, assemblyBox);

    if (doc.hasPcbComponents()) {
        const QJsonArray rows =
            doc.pcbComponents().value(QStringLiteral("components")).toArray();
        r.components = int(rows.size());
        const FootprintLibrary lib = scanFootprintLibrary();
        std::map<QString, LoadedModel> cache; // by pattern
        for (const QJsonValue& v : rows) {
            const QJsonObject o = v.toObject();
            Board3dComponentRow row;
            row.designator = o.value(QStringLiteral("designator")).toString();
            row.pattern = o.value(QStringLiteral("pattern")).toString();
            row.origin = Vec2d{o.value(QStringLiteral("x")).toDouble(),
                               o.value(QStringLiteral("y")).toDouble()};
            row.rotationDeg = o.value(QStringLiteral("rotation")).toDouble();
            row.altiumLayer = o.value(QStringLiteral("altiumLayer")).toInt(0);
            row.bottom = row.altiumLayer == 32;
            if (row.bottom) {
                ++r.bottomSide;
                r.bottomDesignators << row.designator;
            }
            const FootprintEntry* entry = findFootprint(lib, row.pattern);
            if (!entry) {
                ++r.missingFootprint;
                row.state = QStringLiteral("no-footprint");
                row.detail = QStringLiteral("no footprint named '%1' in the footprint library "
                                            "(%2 entrie(s) scanned)")
                                 .arg(row.pattern)
                                 .arg(lib.entries.size());
                r.missingFootprintDesignators << row.designator;
                r.rows.push_back(row);
                continue;
            }
            const FootprintDefinition def = loadFootprint(*entry);
            if (!def.ok) {
                ++r.unreadable;
                row.state = QStringLiteral("unreadable");
                row.detail = def.error;
                r.unreadableDesignators << row.designator;
                r.rows.push_back(row);
                continue;
            }
            const QString key = row.pattern.toUpper();
            auto it = cache.find(key);
            if (it == cache.end()) {
                LoadedModel model;
                loadModelGeometry(def.entry, model);
                it = cache.emplace(key, std::move(model)).first;
            }
            const LoadedModel& model = it->second;
            if (!model.ok) {
                ++r.withoutModel;
                row.state = QStringLiteral("no-model");
                row.detail = model.error;
                r.withoutModelDesignators << row.designator;
                r.rows.push_back(row);
                continue;
            }
            const Placement3d boardM =
                componentPlacement(row.origin, row.rotationDeg, row.bottom);
            Bnd_Box worldBox;
            for (const TopoDS_Shape& shape : model.solids) {
                const TopoDS_Shape inPlace = transformed(shape, boardM);
                if (inPlace.IsNull())
                    continue;
                BRepBndLib::Add(inPlace, worldBox);
                BRepBndLib::Add(inPlace, assemblyBox);
                auto solid = std::make_unique<SolidEntity>(inPlace);
                solid->component = row.designator;
                ColorSpec c;
                c.byLayer = false;
                c.rgb = kBodyRgb;
                solid->setColor(c);
                solid->setExtraValue(QStringLiteral("pcb.body3d"), model.resolvedPath);
                solid->setExtraValue(QStringLiteral("pcb.comp"), row.designator);
                solid->setExtraValue(QStringLiteral("pcb.model"), def.entry.model.path);
                solid->setExtraValue(QStringLiteral("pcb.side"),
                                     row.bottom ? QStringLiteral("bottom") : QStringLiteral("top"));
                asmDoc->addEntity(std::move(solid));
                ++row.solids;
                ++r.bodySolids;
            }
            if (row.solids == 0) {
                ++r.unreadable;
                row.state = QStringLiteral("unreadable");
                row.detail = QStringLiteral("the model produced no placeable solid");
                r.unreadableDesignators << row.designator;
                r.rows.push_back(row);
                continue;
            }
            {
                double xmin = 0.0, ymin = 0.0, zmin = 0.0, xmax = 0.0, ymax = 0.0, zmax = 0.0;
                worldBox.Get(xmin, ymin, zmin, xmax, ymax, zmax);
                row.box.valid = true;
                row.box.xMin = xmin;
                row.box.yMin = ymin;
                row.box.zMin = zmin;
                row.box.xMax = xmax;
                row.box.yMax = ymax;
                row.box.zMax = zmax;
            }
            // ------------------------------------------------- the board's body
            // A top-side body stands ON z = 0; a bottom-side body hangs BELOW
            // it. Anything else runs into the substrate (or floats): measured
            // in millimetres and named.
            if (row.bottom) {
                if (row.box.zMax > kContactMm) {
                    row.sinkMm = row.box.zMax;
                    ++r.overlapping;
                    r.overlappingDesignators << row.designator;
                } else if (row.box.zMax < -kContactMm) {
                    row.gapMm = -row.box.zMax;
                    ++r.floating;
                    r.floatingDesignators << row.designator;
                }
            } else {
                if (row.box.zMin < -kContactMm) {
                    row.sinkMm = -row.box.zMin;
                    ++r.overlapping;
                    r.overlappingDesignators << row.designator;
                } else if (row.box.zMin > kContactMm) {
                    row.gapMm = row.box.zMin;
                    ++r.floating;
                    r.floatingDesignators << row.designator;
                }
            }
            row.state = QStringLiteral("placed");
            ++r.placed;
            r.rows.push_back(row);
        }
    } else {
        r.warnings << QStringLiteral("the document carries no Components6 table: there is no "
                                     "component to place, and the substrate is the whole model");
    }

    // --------------------------------------------------------------- the copper
    // LEVEL 2 (card LIB-11). It is a separate module because it is a separate
    // question: the substrate comes from the outline, the copper from every
    // `pcb.role` object the board draws. It adds its solids to the same throwaway
    // document, so the digest assertion below covers them too.
    r.copperRequested = options.copper;
    if (options.copper) {
        r.copper = buildCopper3d(doc, board, r.thicknessMm, *asmDoc);
        if (!r.copper.ok) {
            r.error = QStringLiteral("the copper was asked for and refused: %1").arg(r.copper.error);
            tx.commit();
            return r;
        }
        if (r.copper.box.valid) {
            Bnd_Box b;
            b.Add(gp_Pnt(r.copper.box.xMin, r.copper.box.yMin, r.copper.box.zMin));
            b.Add(gp_Pnt(r.copper.box.xMax, r.copper.box.yMax, r.copper.box.zMax));
            assemblyBox.Add(b);
        }
        if (r.copper.refused > 0)
            r.warnings << QStringLiteral("%1 copper object(s) are not extrudable and are named with "
                                         "their reason (see the copper report)")
                              .arg(r.copper.refused);
        for (const QString& w : r.copper.warnings)
            r.warnings << w;
    }
    tx.commit();

    if (!assemblyBox.IsVoid()) {
        double xmin = 0.0, ymin = 0.0, zmin = 0.0, xmax = 0.0, ymax = 0.0, zmax = 0.0;
        assemblyBox.Get(xmin, ymin, zmin, xmax, ymax, zmax);
        r.assemblyBox.valid = true;
        r.assemblyBox.xMin = xmin;
        r.assemblyBox.yMin = ymin;
        r.assemblyBox.zMin = zmin;
        r.assemblyBox.xMax = xmax;
        r.assemblyBox.yMax = ymax;
        r.assemblyBox.zMax = zmax;
    }
    if (r.overlapping > 0)
        r.warnings << QStringLiteral("%1 component body/bodies would run INTO the board's body "
                                     "(named with their depth in the rows) — signalled, not moved")
                          .arg(r.overlapping);
    if (r.floating > 0)
        r.warnings << QStringLiteral("%1 component body/bodies do not touch the board (a gap, "
                                     "named in the rows) — signalled, not moved")
                          .arg(r.floating);

    // ----------------------------------------------------------------- export
    if (!options.stepPath.trimmed().isEmpty()) {
        r.stepPath = options.stepPath;
        const StepResult step = exportStep(*asmDoc, options.stepPath);
        if (!step.ok) {
            r.exportError = step.error.isEmpty()
                                ? QStringLiteral("STEP export refused without a reason")
                                : step.error;
            r.warnings << QStringLiteral("STEP export to '%1' failed: %2")
                              .arg(options.stepPath, r.exportError);
        } else {
            r.exported = true;
            r.stepBytes = QFileInfo(options.stepPath).size();
        }
    }

    r.ok = true;
    return r;
}

} // namespace pcb
} // namespace viki
