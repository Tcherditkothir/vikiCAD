#include "pcb/Copper3d.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <Bnd_Box.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <GProp_GProps.hxx>
#include <Standard_Failure.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>
#include <gp_Pnt.hxx>
#include <gp_Vec.hxx>

#include "doc/Document.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/LayerTable.h"
#include "pcb/PadStack.h"
#include "solid/SolidEntity.h"

// See pcb/Copper3d.h for the contract, and for WHERE the copper sits in z (the
// one decision here that a reader could disagree with).
//
// The code is shaped by the three ways this feature could be a lie:
//
//   * A PROFILE THAT IS NOT THE OBJECT'S COPPER. Every profile is built from the
//     object's own numbers — the drawn width swept round (Gerber's round
//     aperture), the pad's real outline at ITS size on THAT layer
//     (pcb::padGeometry, the function the DRC uses too), the pour's ring with the
//     cut-outs it contains (io/PcbDocWriter.cpp's containment rule) — and each
//     solid's measured volume is confronted to its profile's own arithmetic
//     before it is reported.
//   * A LAYER THAT IS NOT WHERE THE BOARD SAYS. Every z comes from the board's
//     own stack, and each layer's placement is printed with its numbers. A pad on
//     the multi-layer code and a via go through the thickness using the DRC/CAM
//     rule (`copperLayersFor`, pcb/LayerTable.h), not a private one.
//   * SILENCE. Every object that cannot be extruded is counted and named,
//     including the copper-role objects that sit on a NON-copper layer (the
//     reference board draws 378 tracks, 23 arcs and 5 regions on its silkscreens
//     and mechanical layers: those are drawings, not copper, and the report says
//     so per role and layer), and the pads whose hole the document does not carry
//     are counted and named instead of being quietly filled.
namespace viki {
namespace pcb {
namespace {

constexpr double kEpsilon = 1e-9;
// The relative slack a measured prism gets against its own arithmetic. One file
// unit is 2.54e-6 mm, so a 0.15 mm pad's area x thickness rounds far below it.
constexpr double kVolumeSlack = 1e-6;

double volumeOf(const TopoDS_Shape& shape)
{
    if (shape.IsNull())
        return 0.0;
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props);
    return std::abs(props.Mass());
}

double surfaceAreaOf(const TopoDS_Shape& shape)
{
    if (shape.IsNull())
        return 0.0;
    GProp_GProps props;
    BRepGProp::SurfaceProperties(shape, props);
    return std::abs(props.Mass());
}

void addBox(Bnd_Box& acc, const TopoDS_Shape& shape)
{
    if (!shape.IsNull())
        BRepBndLib::Add(shape, acc);
}

FootprintModelBox boxFrom(const Bnd_Box& box)
{
    FootprintModelBox out;
    if (box.IsVoid())
        return out;
    double xmin = 0.0, ymin = 0.0, zmin = 0.0, xmax = 0.0, ymax = 0.0, zmax = 0.0;
    box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
    out.valid = true;
    out.xMin = xmin;
    out.yMin = ymin;
    out.zMin = zmin;
    out.xMax = xmax;
    out.yMax = ymax;
    out.zMax = zmax;
    return out;
}

// ---------------------------------------------------------------- the rings
double shoelace(const std::vector<Vec2d>& ring)
{
    if (ring.size() < 3)
        return 0.0;
    double twice = 0.0;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Vec2d& a = ring[i];
        const Vec2d& b = ring[(i + 1) % ring.size()];
        twice += a.x * b.y - b.x * a.y;
    }
    return std::abs(twice) * 0.5;
}

Vec2d centroid(const std::vector<Vec2d>& ring)
{
    Vec2d c{0.0, 0.0};
    if (ring.empty())
        return c;
    for (const Vec2d& p : ring) {
        c.x += p.x;
        c.y += p.y;
    }
    c.x /= double(ring.size());
    c.y /= double(ring.size());
    return c;
}

// The SIGNED area: positive when the ring is wound counter-clockwise. Used to
// give every face the one orientation convention OCCT's face builder needs.
double signedShoelace(const std::vector<Vec2d>& ring)
{
    double twice = 0.0;
    for (size_t i = 0; i < ring.size(); ++i) {
        const Vec2d& a = ring[i];
        const Vec2d& b = ring[(i + 1) % ring.size()];
        twice += a.x * b.y - b.x * a.y;
    }
    return twice * 0.5;
}

std::vector<Vec2d> oriented(const std::vector<Vec2d>& ring, bool wantCcw)
{
    const bool ccw = signedShoelace(ring) > 0.0;
    if (ccw == wantCcw)
        return ring;
    return std::vector<Vec2d>(ring.rbegin(), ring.rend());
}

// Even-odd containment: which pour island a cut-out belongs to (the writer's own
// rule, io/PcbDocWriter.cpp: a hole belongs to the island that CONTAINS it).
bool pointInRing(const std::vector<Vec2d>& ring, const Vec2d& p)
{
    bool inside = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Vec2d& a = ring[i];
        const Vec2d& b = ring[j];
        if (((a.y > p.y) != (b.y > p.y))
            && (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x))
            inside = !inside;
    }
    return inside;
}

// A ring as the project stores it: no repeated closing vertex, no repeats.
std::vector<Vec2d> cleanRing(const std::vector<Vec2d>& in)
{
    std::vector<Vec2d> out;
    out.reserve(in.size());
    for (const Vec2d& p : in)
        if (out.empty() || std::hypot(p.x - out.back().x, p.y - out.back().y) > kEpsilon)
            out.push_back(p);
    while (out.size() >= 2
           && std::hypot(out.front().x - out.back().x, out.front().y - out.back().y) <= kEpsilon)
        out.pop_back();
    return out;
}

// ------------------------------------------------------------- the profiles
enum class ShapeKind { Disc, Polygon, Sweep };

struct Profile {
    ShapeKind kind = ShapeKind::Polygon;
    Vec2d centre;
    double radius = 0.0;
    std::vector<Vec2d> ring;               // Polygon: the outer boundary
    std::vector<std::vector<Vec2d>> holes; // Polygon: cut-outs (a pour)
    std::vector<Vec2d> spine;              // Sweep: the polyline
    double width = 0.0;                    // Sweep: the drawn width
    double area = 0.0;                     // the profile's own arithmetic (mm2)
    // A Sweep of several segments reports the SUM of its segments, an upper bound
    // when they overlap: the volume check then only bounds it from above.
    bool areaIsExact = true;
};

QString layerToken(int layer)
{
    const QString field = pcbLayerField(layer);
    return field.isEmpty() ? QStringLiteral("L%1").arg(layer) : field;
}

struct Item {
    EntityId id = 0;
    QString role;   // track | arc | pad | via | fill | region
    QString net;
    QString label;
    int code = 0;            // pcb.layer as the file states it
    std::vector<int> layers; // the copper layers this object puts copper on
    Profile profile;         // the one outline (all its layers)
    bool perLayer = false;   // a pad whose table states another size per layer
    PadFrame frame;
    PadStack stack;
    double drillMm = 0.0;    // pcb.drill, when the document carries one
    QString refuse;          // non-empty = named, not extruded

    // The object's outline on `layer` (mm, document plane).
    Profile profileOn(int layer) const
    {
        if (!perLayer)
            return profile;
        Profile p;
        const PadSize size = stack.sizeOn(layer, frame.size);
        const PadGeometry g = padGeometry(frame.centre, size, frame.rotation, frame.shape);
        if (g.circle) {
            p.kind = ShapeKind::Disc;
            p.centre = g.centre;
            p.radius = g.radius;
            p.area = M_PI * g.radius * g.radius;
            return p;
        }
        p.kind = ShapeKind::Polygon;
        p.ring = cleanRing(g.outline);
        p.area = shoelace(p.ring);
        return p;
    }

    // Where a drill would be, when one is stated: a pad's own placement, else the
    // outline's centre.
    Vec2d drillCentre() const
    {
        if (role == QLatin1String("pad") && frame.size.w > 0.0 && frame.size.h > 0.0)
            return frame.centre;
        const Profile p = profileOn(layers.empty() ? code : layers.front());
        if (p.kind == ShapeKind::Disc)
            return p.centre;
        return centroid(p.ring);
    }
};

// ------------------------------------------------------------------ the faces
bool discFace(const Vec2d& centre, double radius, double z, TopoDS_Face& out)
{
    if (radius <= kEpsilon)
        return false;
    const gp_Ax2 axis(gp_Pnt(centre.x, centre.y, z), gp_Dir(0.0, 0.0, 1.0));
    BRepBuilderAPI_MakeWire wire;
    wire.Add(BRepBuilderAPI_MakeEdge(gp_Circ(axis, radius)).Edge());
    if (!wire.IsDone())
        return false;
    BRepBuilderAPI_MakeFace face(wire.Wire());
    if (!face.IsDone())
        return false;
    out = face.Face();
    return true;
}

// THE HOLE IN THE FILM (card LIB-12). A stated drill is not only a barrel: the
// copper of every layer it crosses loses the disc. Cutting the barrel alone left
// the layer's area — and therefore its volume — at the upper bound this card
// exists to end (measured: the films did not move at all while the solids dropped
// by 47.40 mm3). The faces are built on z = 0 and the solids are placed by
// prismOf, so the disc is built on z = 0 too.
enum class FaceCut {
    Cut,     // a disc was removed: `out` is the remaining copper
    Emptied, // the hole is at least the copper: nothing of the film is left
    Failed   // OCCT answered nothing: the caller keeps the undrilled face and SAYS so
};

FaceCut cutDiscFromFace(const TopoDS_Shape& face, const Vec2d& centre, double radius,
                        TopoDS_Shape& out)
{
    TopoDS_Face disc;
    if (!discFace(centre, radius, 0.0, disc))
        return FaceCut::Failed;
    BRepAlgoAPI_Cut cut(face, disc);
    if (!cut.IsDone() || cut.Shape().IsNull())
        return FaceCut::Failed;
    out = cut.Shape();
    return surfaceAreaOf(out) > 0.0 ? FaceCut::Cut : FaceCut::Emptied;
}

TopoDS_Wire ringWire(const std::vector<Vec2d>& ring, double z, bool& ok)
{
    BRepBuilderAPI_MakePolygon poly;
    for (const Vec2d& p : ring)
        poly.Add(gp_Pnt(p.x, p.y, z));
    poly.Close();
    ok = poly.IsDone();
    return ok ? poly.Wire() : TopoDS_Wire();
}

// A planar face from a ring and its cut-outs. THE WINDING IS FORCED: the outer
// ring counter-clockwise, every cut-out clockwise. OCCT's face builder adds a
// wire exactly as it is given, so a cut-out wound the same way as its island
// comes out as an EXTRA FACE instead of a hole — measured while writing this: a
// 2 x 2 island with a 1 x 1 cut-out enclosed 5 mm2, not 3. The face's own area is
// then confronted to the ring's arithmetic before it is accepted.
bool polygonFace(const std::vector<Vec2d>& outer, const std::vector<std::vector<Vec2d>>& holes,
                 double z, TopoDS_Face& out, QString& why)
{
    bool ok = false;
    const TopoDS_Wire wire = ringWire(oriented(outer, true), z, ok);
    if (!ok) {
        why = QStringLiteral("its ring does not close into a wire");
        return false;
    }
    BRepBuilderAPI_MakeFace face(wire);
    if (!face.IsDone()) {
        why = QStringLiteral("its ring does not bound a planar face (it may cross itself)");
        return false;
    }
    for (const std::vector<Vec2d>& hole : holes) {
        bool hok = false;
        const TopoDS_Wire hw = ringWire(oriented(hole, false), z, hok);
        if (!hok) {
            why = QStringLiteral("a cut-out ring does not close into a wire");
            return false;
        }
        face.Add(hw);
        if (!face.IsDone()) {
            why = QStringLiteral("a cut-out ring is not inside its island");
            return false;
        }
    }
    out = face.Face();
    double expected = std::abs(signedShoelace(outer));
    for (const std::vector<Vec2d>& hole : holes)
        expected -= std::abs(signedShoelace(hole));
    const double measured = surfaceAreaOf(out);
    if (std::abs(measured - expected) > 1e-6 * std::max(1.0, std::abs(expected))) {
        why = QStringLiteral("its face encloses %1 mm2 where its ring and its cut-outs give %2 mm2")
                  .arg(measured, 0, 'f', 6)
                  .arg(expected, 0, 'f', 6);
        return false;
    }
    return true;
}

// THE STADIUM: one segment swept by a disc of radius width/2 — Gerber's round
// aperture along a track — i.e. a rectangle with two half-discs. Built as ONE
// wire (two lines, two semicircles), so the common two-vertex track needs no
// boolean at all. The arc directions were MEASURED, not guessed: at `a` the arc
// runs a+n -> a-n and at `b` it runs b-n -> b+n, with `n` the unit direction
// rotated +90 degrees; the other choice bulges inward and gave a "stadium" of
// 9.2146 mm2 where the arithmetic says 10.7854 (probed before this file existed).
bool stadiumFace(const Vec2d& a, const Vec2d& b, double width, double z, TopoDS_Face& out)
{
    const double r = width * 0.5;
    if (r <= kEpsilon)
        return false;
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double len = std::hypot(dx, dy);
    if (len <= kEpsilon)
        return discFace(a, r, z, out);
    const double nx = -dy / len * r;
    const double ny = dx / len * r;
    const gp_Ax2 axisA(gp_Pnt(a.x, a.y, z), gp_Dir(0.0, 0.0, 1.0));
    const gp_Ax2 axisB(gp_Pnt(b.x, b.y, z), gp_Dir(0.0, 0.0, 1.0));
    const gp_Circ circA(axisA, r);
    const gp_Circ circB(axisB, r);
    BRepBuilderAPI_MakeWire wire;
    wire.Add(BRepBuilderAPI_MakeEdge(gp_Pnt(a.x + nx, a.y + ny, z),
                                     gp_Pnt(b.x + nx, b.y + ny, z))
                 .Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(circB, gp_Pnt(b.x - nx, b.y - ny, z),
                                     gp_Pnt(b.x + nx, b.y + ny, z))
                 .Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(gp_Pnt(b.x - nx, b.y - ny, z),
                                     gp_Pnt(a.x - nx, a.y - ny, z))
                 .Edge());
    wire.Add(BRepBuilderAPI_MakeEdge(circA, gp_Pnt(a.x + nx, a.y + ny, z),
                                     gp_Pnt(a.x - nx, a.y - ny, z))
                 .Edge());
    if (!wire.IsDone())
        return false;
    BRepBuilderAPI_MakeFace face(wire.Wire());
    if (!face.IsDone())
        return false;
    out = face.Face();
    return true;
}

double stadiumArea(const Vec2d& a, const Vec2d& b, double width)
{
    const double r = width * 0.5;
    return width * std::hypot(b.x - a.x, b.y - a.y) + M_PI * r * r;
}

TopoDS_Shape prismOf(const TopoDS_Shape& face, double zMin, double thickness)
{
    if (face.IsNull() || thickness <= kEpsilon)
        return TopoDS_Shape();
    gp_Trsf move;
    move.SetTranslation(gp_Vec(0.0, 0.0, zMin));
    const TopoDS_Shape atZ = BRepBuilderAPI_Transform(face, move, true).Shape();
    BRepPrimAPI_MakePrism prism(atZ, gp_Vec(0.0, 0.0, thickness));
    if (!prism.IsDone())
        return TopoDS_Shape();
    return prism.Shape();
}

// The solid of one profile between zMin and zMin+thickness. `faces`, when given,
// receives the planar profiles used — the layer's union area is the fusion of
// theirs.
TopoDS_Shape solidOf(const Profile& p, double zMin, double thickness,
                     std::vector<TopoDS_Face>* faces, QString& why)
{
    if (thickness <= kEpsilon) {
        why = QStringLiteral("its layer states no thickness");
        return TopoDS_Shape();
    }
    // The profiles are built on z = 0 and PLACED by prismOf: building them at zMin
    // and translating again put every solid one zMin too low (measured on the first
    // run: a bottom pad landed at -0.89408 instead of -0.44704 mm).
    if (p.kind == ShapeKind::Disc) {
        TopoDS_Face face;
        if (!discFace(p.centre, p.radius, 0.0, face)) {
            why = QStringLiteral("its circle does not bound a face");
            return TopoDS_Shape();
        }
        if (faces)
            faces->push_back(face);
        return prismOf(face, zMin, thickness);
    }
    if (p.kind == ShapeKind::Polygon) {
        if (p.ring.size() < 3) {
            why = QStringLiteral("its ring carries %1 vertex/vertices").arg(p.ring.size());
            return TopoDS_Shape();
        }
        TopoDS_Face face;
        if (!polygonFace(p.ring, p.holes, 0.0, face, why))
            return TopoDS_Shape();
        if (faces)
            faces->push_back(face);
        return prismOf(face, zMin, thickness);
    }
    // A swept polyline: one stadium per segment, fused. A two-vertex track (every
    // routed track on the reference board) never reaches the fusion.
    if (p.spine.size() < 2) {
        why = QStringLiteral("its polyline carries %1 vertex/vertices").arg(p.spine.size());
        return TopoDS_Shape();
    }
    if (p.width <= kEpsilon) {
        why = QStringLiteral("it is an open polyline of width 0, which encloses no copper");
        return TopoDS_Shape();
    }
    TopoDS_Shape acc;
    for (size_t i = 0; i + 1 < p.spine.size(); ++i) {
        TopoDS_Face face;
        if (!stadiumFace(p.spine[i], p.spine[i + 1], p.width, 0.0, face)) {
            why = QStringLiteral("a segment of its spine does not sweep into a face");
            return TopoDS_Shape();
        }
        if (faces)
            faces->push_back(face);
        const TopoDS_Shape seg = prismOf(face, zMin, thickness);
        if (seg.IsNull()) {
            why = QStringLiteral("a segment of its spine does not extrude");
            return TopoDS_Shape();
        }
        if (acc.IsNull()) {
            acc = seg;
            continue;
        }
        BRepAlgoAPI_Fuse fuse(acc, seg);
        if (!fuse.IsDone()) {
            why = QStringLiteral("two segments of its spine do not fuse");
            return TopoDS_Shape();
        }
        acc = fuse.Shape();
    }
    return acc;
}

} // namespace

// -------------------------------------------------------------- the z frame
CopperStack copperStackOf(const QJsonObject& board, double substrateThicknessMm,
                          const std::vector<int>& namedLayers)
{
    CopperStack out;
    out.substrateZMax = 0.0;
    out.substrateZMin = -substrateThicknessMm;

    // The stack, top to bottom, with the depth at which each physical layer
    // starts. A copper layer's z IS that depth: the board states it, so it is
    // read, never distributed evenly.
    struct StackSlot {
        double depth = 0.0; // z of the layer's top face is -depth
        double height = 0.0;
    };
    std::vector<StackSlot> copperSlots;
    double depth = 0.0;
    const QJsonObject stack = board.value(QStringLiteral("stack")).toObject();
    for (const QJsonValue& v : stack.value(QStringLiteral("layers")).toArray()) {
        const QJsonObject l = v.toObject();
        const double h = l.value(QStringLiteral("height")).toDouble(0.0);
        if (l.value(QStringLiteral("kind")).toString() == QLatin1String("copper"))
            copperSlots.push_back(StackSlot{depth, h});
        depth += h;
    }

    // The copper layer count comes from the STACK, because that is what decides
    // which copper layers a multi-layer pad reaches; the codes the objects name
    // are merged in, so a board whose stack is incomplete still places what it
    // draws.
    std::vector<int> codes;
    const auto addCode = [&codes](int l) {
        if (l >= 1 && l <= 32 && std::find(codes.begin(), codes.end(), l) == codes.end()) {
            codes.push_back(l);
            std::sort(codes.begin(), codes.end());
        }
    };
    const int stackCount = int(copperSlots.size());
    if (stackCount == 1) {
        addCode(1);
    } else if (stackCount == 2) {
        addCode(1);
        addCode(32);
    } else if (stackCount > 2) {
        addCode(1);
        for (int i = 2; i <= stackCount - 1; ++i)
            addCode(i);
        addCode(32);
    }
    for (const int l : namedLayers)
        addCode(l);

    if (codes.empty()) {
        out.ok = true;
        return out;
    }

    double topThickness = 0.0, bottomThickness = 0.0;
    if (!copperSlots.empty()) {
        topThickness = copperSlots.front().height;
        bottomThickness = copperSlots.back().height;
        out.thicknessSource =
            QStringLiteral("the board's own stack (copper %1 mm on top, %2 mm on the bottom)")
                .arg(topThickness, 0, 'f', 6)
                .arg(bottomThickness, 0, 'f', 6);
    } else {
        topThickness = bottomThickness = out.defaultThicknessMm;
        out.thicknessSource = QStringLiteral("default %1 mm — the board states no copper layer in "
                                             "its stack")
                                  .arg(out.defaultThicknessMm, 0, 'f', 3);
        out.notes << QStringLiteral("the stack states no copper thickness: every film is %1 mm "
                                    "(1 oz), a DEFAULT and named as one")
                         .arg(out.defaultThicknessMm, 0, 'f', 3);
    }
    out.topThicknessMm = topThickness;
    out.bottomThicknessMm = bottomThickness;

    const int n = int(codes.size());
    for (int i = 0; i < n; ++i) {
        CopperLayerFrame frame;
        frame.layer = codes[size_t(i)];
        frame.token = layerToken(frame.layer);
        const bool isTop = i == 0;
        const bool isBottom = i == n - 1;
        if (isTop) {
            frame.thicknessMm = topThickness;
            frame.zMin = 0.0;
            frame.zMax = topThickness;
            frame.posed = true;
            frame.placement = QStringLiteral("posed on the top face (z = 0), z [%1, %2] mm")
                                  .arg(frame.zMin, 0, 'f', 6)
                                  .arg(frame.zMax, 0, 'f', 6);
        } else if (isBottom) {
            frame.thicknessMm = bottomThickness;
            frame.zMin = out.substrateZMin - bottomThickness;
            frame.zMax = out.substrateZMin;
            frame.posed = true;
            frame.placement =
                QStringLiteral("posed under the bottom face (z = %1), z [%2, %3] mm")
                    .arg(out.substrateZMin, 0, 'f', 6)
                    .arg(frame.zMin, 0, 'f', 6)
                    .arg(frame.zMax, 0, 'f', 6);
        } else {
            // Buried: the depth the stack states for this copper layer.
            const size_t slot = size_t(i);
            if (slot < copperSlots.size()) {
                frame.thicknessMm = copperSlots[slot].height;
                frame.zMax = -copperSlots[slot].depth;
                frame.zMin = frame.zMax - frame.thicknessMm;
                frame.posed = false;
                frame.placement =
                    QStringLiteral("buried where the stack puts it, z [%1, %2] mm — an inner layer "
                                   "is not visible from outside")
                        .arg(frame.zMin, 0, 'f', 6)
                        .arg(frame.zMax, 0, 'f', 6);
            } else {
                frame.placeable = false;
                frame.thicknessMm = 0.0;
                frame.placement =
                    QStringLiteral("NOT PLACED — the stack states %1 copper layer(s) and the board "
                                   "uses %2: an inner layer's z would be invented")
                        .arg(copperSlots.size())
                        .arg(n);
                out.notes << frame.placement;
            }
        }
        out.layers.push_back(frame);
    }
    out.ok = true;
    return out;
}

// --------------------------------------------------------------------- main
Copper3dReport buildCopper3d(const Document& doc, const QJsonObject& board,
                             double substrateThicknessMm, Document& assembly,
                             const Copper3dOptions& options)
{
    Copper3dReport r;

    // ------------------------------------------------- pre-pass: the layer codes
    std::vector<int> namedLayers;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("pcb.role")).toString().isEmpty())
            continue;
        const int code = x.value(QStringLiteral("pcb.layer")).toInt(0);
        if (code >= 1 && code <= 32
            && std::find(namedLayers.begin(), namedLayers.end(), code) == namedLayers.end()) {
            namedLayers.push_back(code);
            std::sort(namedLayers.begin(), namedLayers.end());
        }
    }
    r.stack = copperStackOf(board, substrateThicknessMm, namedLayers);
    if (!r.stack.ok) {
        r.error = r.stack.error.isEmpty() ? QStringLiteral("the copper stack is not known")
                                          : r.stack.error;
        return r;
    }
    if (r.stack.layers.empty()) {
        r.warnings << QStringLiteral("the board uses no copper layer: there is no copper to "
                                     "extrude");
        r.ok = true;
        return r;
    }
    QHash<int, const CopperLayerFrame*> frameOf;
    for (const CopperLayerFrame& f : r.stack.layers)
        frameOf.insert(f.layer, &f);
    std::vector<int> boardLayers;
    for (const CopperLayerFrame& f : r.stack.layers)
        boardLayers.push_back(f.layer);
    std::sort(boardLayers.begin(), boardLayers.end());

    // ------------------------------------------------------------- collect
    std::vector<Item> items;
    std::map<int, std::vector<std::pair<EntityId, std::vector<Vec2d>>>> holeRings;
    std::map<QString, int> offCopper; // "role on layer N" -> count
    std::map<QString, int> refusesByReason;
    QStringList refuseNames;

    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (role != QLatin1String("track") && role != QLatin1String("arc")
            && role != QLatin1String("pad") && role != QLatin1String("via")
            && role != QLatin1String("fill") && role != QLatin1String("region")
            && role != QLatin1String("region_hole"))
            continue;
        const int code = x.value(QStringLiteral("pcb.layer")).toInt(0);
        const auto* circ = dynamic_cast<const CircleEntity*>(e);
        const auto* pl = dynamic_cast<const PolylineEntity*>(e);

        if (role == QLatin1String("region_hole")) {
            // A cut-out is copper REMOVED: read here, subtracted from the island
            // that contains it, never extruded on its own.
            ++r.cutOuts;
            if (!pl || !pl->isClosed() || pl->vertices().size() < 3) {
                ++r.orphanHoles;
                refusesByReason[QStringLiteral("a cut-out ring is not a closed ring")] += 1;
                continue;
            }
            std::vector<Vec2d> ring;
            for (const PolyVertex& v : pl->vertices())
                ring.push_back(v.pos);
            ring = cleanRing(ring);
            if (ring.size() >= 3)
                holeRings[code].emplace_back(id, ring);
            continue;
        }

        Item item;
        item.id = id;
        item.role = role;
        item.code = code;
        item.net = x.value(QStringLiteral("pcb.net")).toString();
        const QString comp = x.value(QStringLiteral("pcb.comp")).toString();
        const QString padName = x.value(QStringLiteral("pcb.pad")).toString();
        const QString zone = x.value(QStringLiteral("pcb.zone")).toString();
        if (role == QLatin1String("pad"))
            item.label = comp.isEmpty() && padName.isEmpty()
                             ? QStringLiteral("pad")
                             : QStringLiteral("%1.%2").arg(comp, padName);
        else if (role == QLatin1String("via"))
            item.label = QStringLiteral("via@%1").arg(item.net.isEmpty()
                                                          ? QStringLiteral("(no net)")
                                                          : item.net);
        else if (role == QLatin1String("region"))
            item.label = zone.isEmpty() ? QStringLiteral("pour")
                                        : QStringLiteral("pour %1").arg(zone);
        else
            item.label = role;

        if (!circ && !pl) {
            item.refuse = QStringLiteral("its entity type carries no copper outline");
        } else if (circ) {
            item.profile.kind = ShapeKind::Disc;
            item.profile.centre = circ->center();
            item.profile.radius = circ->radius();
            item.profile.area = M_PI * circ->radius() * circ->radius();
        } else {
            for (const PolyVertex& v : pl->vertices())
                if (std::abs(v.bulge) > 1e-12) {
                    item.refuse =
                        QStringLiteral("it carries bulge arcs, which this extruder does not "
                                       "sweep (and does not draw as their chords either — that "
                                       "would be a different shape)");
                    break;
                }
            if (item.refuse.isEmpty()) {
                if (pl->isClosed() && pl->width() <= kEpsilon) {
                    item.profile.kind = ShapeKind::Polygon;
                    std::vector<Vec2d> ring;
                    for (const PolyVertex& v : pl->vertices())
                        ring.push_back(v.pos);
                    item.profile.ring = cleanRing(ring);
                    item.profile.area = shoelace(item.profile.ring);
                } else {
                    item.profile.kind = ShapeKind::Sweep;
                    for (const PolyVertex& v : pl->vertices())
                        item.profile.spine.push_back(v.pos);
                    item.profile.width = pl->width();
                    double sum = 0.0;
                    for (size_t i = 0; i + 1 < item.profile.spine.size(); ++i)
                        sum += stadiumArea(item.profile.spine[i], item.profile.spine[i + 1],
                                           item.profile.width);
                    item.profile.area = sum;
                    item.profile.areaIsExact = item.profile.spine.size() <= 2;
                }
            }
        }

        // A pad's per-layer table, read by the DRC's own reader.
        if (role == QLatin1String("pad")) {
            const PadStack s = padStackOf(*e);
            if (!s.empty() && padFrame(*e, item.frame)) {
                item.stack = s;
                for (const int layer : s.layers()) {
                    const PadLayerEntry* entry = s.entryFor(layer);
                    if (entry && entry->hasSize
                        && (std::abs(entry->size.w - item.frame.size.w) > 1e-6
                            || std::abs(entry->size.h - item.frame.size.h) > 1e-6)) {
                        item.perLayer = true;
                        break;
                    }
                }
            }
        }
        const QJsonValue drill = x.value(QStringLiteral("pcb.drill"));
        if (drill.isDouble() && drill.toDouble() > kEpsilon)
            item.drillMm = drill.toDouble();

        // Which copper layers it puts copper on: the one rule the DRC and the CAM
        // share, plus the via's own span.
        item.layers = copperLayersFor(code, boardLayers);
        if (role == QLatin1String("via")) {
            item.layers.clear();
            const QStringList lr =
                x.value(QStringLiteral("pcb.via_layers")).toString().split(QLatin1Char('-'));
            if (lr.size() == 2) {
                const int a = lr.at(0).toInt();
                const int b = lr.at(1).toInt();
                for (const int layer : boardLayers)
                    if (layer >= std::min(a, b) && layer <= std::max(a, b))
                        item.layers.push_back(layer);
            }
            if (item.layers.empty() && isCopperLayer(code))
                item.layers = {code};
        }
        if (role == QLatin1String("pad") && !item.stack.empty()) {
            for (const int layer : item.stack.layers())
                if (isCopperLayer(layer)
                    && std::find(item.layers.begin(), item.layers.end(), layer)
                           == item.layers.end()) {
                    item.layers.push_back(layer);
                    std::sort(item.layers.begin(), item.layers.end());
                }
        }
        items.push_back(std::move(item));
    }
    r.objects = int(items.size());

    // ------------------------------------------------- the cut-outs, placed
    for (auto& entry : holeRings) {
        const int layer = entry.first;
        for (const auto& hole : entry.second) {
            Item* best = nullptr;
            for (Item& item : items) {
                if (item.role != QLatin1String("region") || item.code != layer)
                    continue;
                if (item.profile.kind != ShapeKind::Polygon || item.profile.ring.size() < 3)
                    continue;
                if (!pointInRing(item.profile.ring, hole.second.front()))
                    continue;
                // The smallest containing island owns it (islands can nest).
                if (!best || shoelace(item.profile.ring) < shoelace(best->profile.ring))
                    best = &item;
            }
            if (!best) {
                ++r.orphanHoles;
                refusesByReason[QStringLiteral("a cut-out ring no island on its layer contains")]
                    += 1;
                if (refuseNames.size() < 20)
                    refuseNames << QStringLiteral("region_hole#%1 (layer %2)")
                                       .arg(hole.first)
                                       .arg(layer);
                continue;
            }
            best->profile.holes.push_back(hole.second);
            double area = shoelace(best->profile.ring);
            for (const std::vector<Vec2d>& h : best->profile.holes)
                area -= shoelace(h);
            best->profile.area = std::max(0.0, area);
        }
    }

    // ------------------------------------------------------------- extrude
    struct LayerAcc {
        CopperLayerReport rep;
        // The layer's copper as PLANAR FACES (built on z = 0), one per object or
        // per swept segment. Shapes, not faces, because cutting a stated drill out
        // of one returns what OCCT returns: a face with an inner wire, a compound
        // of them, or nothing at all when the hole is bigger than the copper.
        std::vector<TopoDS_Shape> faces;
        Bnd_Box box;
    };
    std::map<int, LayerAcc> accs;
    for (const CopperLayerFrame& f : r.stack.layers) {
        LayerAcc acc;
        acc.rep.frame = f;
        accs.emplace(f.layer, std::move(acc));
    }
    struct FamAcc {
        int objects = 0;
        int solids = 0;
        double gross = 0.0;
        Bnd_Box box;
    };
    std::map<int, std::map<QString, FamAcc>> famAcc;
    Bnd_Box copperBox;

    for (Item& item : items) {
        if (!item.refuse.isEmpty()) {
            ++r.refused;
            refusesByReason[item.refuse] += 1;
            if (refuseNames.size() < 20)
                refuseNames << QStringLiteral("%1 '%2'").arg(item.role, item.label);
            continue;
        }
        if (item.layers.empty()) {
            ++r.notOnCopper;
            offCopper[QStringLiteral("%1 on layer %2").arg(item.role).arg(item.code)] += 1;
            continue;
        }
        const CopperLayerFrame* first = frameOf.value(item.layers.front(), nullptr);
        const CopperLayerFrame* last = frameOf.value(item.layers.back(), nullptr);
        if (!first || !last || !first->placeable || !last->placeable) {
            ++r.refused;
            refusesByReason[QStringLiteral("the stack does not place its layer in z")] += 1;
            if (refuseNames.size() < 20)
                refuseNames << QStringLiteral("%1 '%2'").arg(item.role, item.label);
            continue;
        }
        if (first->thicknessMm <= kEpsilon || last->thicknessMm <= kEpsilon) {
            ++r.refused;
            refusesByReason[QStringLiteral("the stack states no copper thickness for its layer")]
                += 1;
            continue;
        }
        const double zMax = first->zMax;
        const double zMin = last->zMin;
        const double span = zMax - zMin;
        const int layerCount = int(item.layers.size());

        // ---- the solid(s)
        TopoDS_Shape solid;
        QString why;
        std::map<int, std::vector<TopoDS_Shape>> facesOfLayer;
        if (!item.perLayer) {
            const Profile p = item.profileOn(item.layers.front());
            std::vector<TopoDS_Face> faces;
            solid = solidOf(p, zMin, span, &faces, why);
            for (const int layer : item.layers)
                facesOfLayer[layer].assign(faces.begin(), faces.end());
        } else {
            // A pad whose table states another size per layer: one slab per layer
            // plus a barrel at the outermost outline between them, fused.
            TopoDS_Shape acc;
            for (const int layer : item.layers) {
                const CopperLayerFrame* f = frameOf.value(layer, nullptr);
                if (!f || f->thicknessMm <= kEpsilon)
                    continue;
                const Profile p = item.profileOn(layer);
                std::vector<TopoDS_Face> lf;
                const TopoDS_Shape slab = solidOf(p, f->zMin, f->thicknessMm, &lf, why);
                if (slab.IsNull())
                    break;
                facesOfLayer[layer].assign(lf.begin(), lf.end());
                if (acc.IsNull()) {
                    acc = slab;
                    continue;
                }
                BRepAlgoAPI_Fuse fuse(acc, slab);
                if (!fuse.IsDone()) {
                    acc = TopoDS_Shape();
                    why = QStringLiteral("its slabs do not fuse");
                    break;
                }
                acc = fuse.Shape();
            }
            if (!acc.IsNull() && layerCount > 1) {
                const Profile p = item.profileOn(item.layers.front());
                const TopoDS_Shape barrel = solidOf(p, zMin, span, nullptr, why);
                if (barrel.IsNull()) {
                    acc = TopoDS_Shape();
                } else {
                    BRepAlgoAPI_Fuse fuse(acc, barrel);
                    if (!fuse.IsDone()) {
                        acc = TopoDS_Shape();
                        why = QStringLiteral("its slabs and its barrel do not fuse");
                    } else {
                        acc = fuse.Shape();
                    }
                }
            }
            solid = acc;
        }
        if (solid.IsNull()) {
            ++r.refused;
            refusesByReason[why.isEmpty() ? QStringLiteral("its profile does not extrude") : why]
                += 1;
            if (refuseNames.size() < 20)
                refuseNames << QStringLiteral("%1 '%2'").arg(item.role, item.label);
            continue;
        }

        // ---- the hole, when the document states one
        //
        // `MakeCylinder::IsDone()` answers FALSE on this OCCT even though the
        // cylinder builds (measured while writing this: the first drill test read
        // "not done" and the pad kept its hole — the check is Shape().IsNull(),
        // which asks the question that matters).
        if (item.drillMm > kEpsilon) {
            const double rr = item.drillMm * 0.5;
            const Vec2d c = item.drillCentre();
            const gp_Ax2 axis(gp_Pnt(c.x, c.y, zMin - 1.0), gp_Dir(0.0, 0.0, 1.0));
            BRepPrimAPI_MakeCylinder cyl(axis, rr, span + 2.0);
            const TopoDS_Shape barrel = cyl.Shape();
            if (!barrel.IsNull()) {
                BRepAlgoAPI_Cut cut(solid, barrel);
                if (cut.IsDone()) {
                    solid = cut.Shape();
                    ++r.holesKnown;
                    r.drillVolumeMm3 += M_PI * rr * rr * span;
                    // …and the FILM loses the same disc, on every layer this object
                    // puts copper on. Without this the per-layer area stays the
                    // undrilled profile and its volume is still an upper bound.
                    for (const int layer : item.layers) {
                        auto fit = facesOfLayer.find(layer);
                        if (fit == facesOfLayer.end())
                            continue;
                        std::vector<TopoDS_Shape> kept;
                        kept.reserve(fit->second.size());
                        int cutHere = 0, emptiedHere = 0, failedHere = 0;
                        double before = 0.0, after = 0.0;
                        for (const TopoDS_Shape& f : fit->second) {
                            const double area = surfaceAreaOf(f);
                            before += area;
                            TopoDS_Shape drilledFace;
                            switch (cutDiscFromFace(f, c, rr, drilledFace)) {
                            case FaceCut::Cut:
                                kept.push_back(drilledFace);
                                after += surfaceAreaOf(drilledFace);
                                ++cutHere;
                                break;
                            case FaceCut::Emptied:
                                ++emptiedHere; // the hole is at least the copper
                                break;
                            case FaceCut::Failed:
                                kept.push_back(f);
                                after += area;
                                ++failedHere;
                                break;
                            }
                        }
                        fit->second = kept;
                        if (failedHere > 0 || cutHere + emptiedHere == 0)
                            r.warnings << QStringLiteral("%1 '%2' (layer %3): its stated drill "
                                                         "does not cut a disc out of the film — "
                                                         "the layer's area keeps the undrilled "
                                                         "profile there, and this line says so")
                                              .arg(item.role, item.label)
                                              .arg(layer);
                        // What the film ACTUALLY lost on this layer, measured on the
                        // faces themselves (a disc that only clips a segment of a
                        // swept track removes less than its pi r^2, and a hole wider
                        // than the copper removes exactly the copper).
                        auto ait = accs.find(layer);
                        if (ait != accs.end()) {
                            ++ait->second.rep.drilled;
                            ait->second.rep.drillAreaMm2 += std::max(0.0, before - after);
                        }
                    }
                }
            } else {
                ++r.refused;
                refusesByReason[QStringLiteral("its stated drill does not build a barrel")] += 1;
            }
        }

        // ---- its own arithmetic against the measured prism
        const double measured = volumeOf(solid);

        // A HOLE THAT IS THE COPPER (card LIB-12). A 2.4 mm NPTH pad drawn 2.4 mm
        // round states as much hole as copper: the cut removes everything and there
        // is no solid to add. It is COUNTED and NAMED, and the layer still counts
        // the pad — the file flashes it too, and the .GTL/.GBL cross-check is
        // exactly what says so.
        const bool consumed = item.drillMm > kEpsilon && measured <= kEpsilon;
        if (consumed) {
            ++r.consumedByDrill;
            if (r.consumedDetail.size() < 20)
                r.consumedDetail << QStringLiteral("%1 '%2' (%3 mm hole, layer %4)")
                                        .arg(item.role, item.label)
                                        .arg(item.drillMm, 0, 'f', 4)
                                        .arg(item.code);
        }
        if (!item.perLayer) {
            const Profile shown = item.profileOn(item.layers.front());
            double analytic = shown.area * span;
            if (item.drillMm > kEpsilon)
                analytic -= M_PI * (item.drillMm * 0.5) * (item.drillMm * 0.5) * span;
            const double slack = kVolumeSlack * std::max(1.0, std::abs(analytic));
            if (shown.areaIsExact && std::abs(measured - analytic) > slack)
                r.warnings << QStringLiteral("%1 '%2': its prism measures %3 mm3 where its "
                                             "profile x thickness gives %4 mm3 — named, not "
                                             "smoothed")
                                  .arg(item.role, item.label)
                                  .arg(measured, 0, 'f', 6)
                                  .arg(analytic, 0, 'f', 6);
            if (!shown.areaIsExact && measured > analytic + slack)
                r.warnings << QStringLiteral("%1 '%2': its prism measures %3 mm3, more than the sum "
                                             "of its swept segments (%4 mm3) — that cannot happen")
                                  .arg(item.role, item.label)
                                  .arg(measured, 0, 'f', 6)
                                  .arg(analytic, 0, 'f', 6);
        }

        // ---- the entity, named by layer and role (the STEP part name)
        if (!consumed) {
            auto entity = std::make_unique<SolidEntity>(solid);
            entity->component = QStringLiteral("CU_%1/%2").arg(layerToken(first->layer),
                                                               item.role.toUpper());
            ColorSpec colour;
            colour.byLayer = false;
            colour.rgb = pcbLayerInfo(first->layer).rgb; // the CAM palette, not a new one
            entity->setColor(colour);
            entity->setExtraValue(QStringLiteral("pcb.copper3d"), item.role);
            entity->setExtraValue(QStringLiteral("pcb.layer"), first->layer);
            if (!item.net.isEmpty())
                entity->setExtraValue(QStringLiteral("pcb.net"), item.net);
            entity->setExtraValue(QStringLiteral("pcb.side"),
                                  first->layer == 1
                                      ? QStringLiteral("top")
                                      : (first->layer == 32 ? QStringLiteral("bottom")
                                                            : QStringLiteral("inner")));
            if (layerCount > 1)
                entity->setExtraValue(QStringLiteral("pcb.through"),
                                      QStringLiteral("%1-%2").arg(first->layer).arg(last->layer));
            if (!item.label.isEmpty())
                entity->setExtraValue(QStringLiteral("pcb.label"), item.label);
            assembly.addEntity(std::move(entity));

            // ---- the bookkeeping
            ++r.extruded;
            ++r.solids;
            r.solidVolumeMm3 += measured;
            addBox(copperBox, solid);
        }
        for (const int layer : item.layers) {
            auto accIt = accs.find(layer);
            if (accIt == accs.end())
                continue;
            LayerAcc& acc = accIt->second;
            const CopperLayerFrame* f = frameOf.value(layer, nullptr);
            const double t = f ? f->thicknessMm : 0.0;
            const Profile pl = item.profileOn(layer);
            // LIB-12: the film of a DRILLED object is its profile MINUS the disc —
            // a film with a hole in it, not a full pad. Floored at 0 for a hole at
            // least as wide as the copper, which is the answer the face cut gives
            // too (FaceCut::Emptied).
            const double holeArea =
                item.drillMm > kEpsilon ? M_PI * item.drillMm * item.drillMm * 0.25 : 0.0;
            const double film = std::max(0.0, pl.area - holeArea) * t;
            ++acc.rep.objects;
            if (!consumed)
                ++acc.rep.extruded;
            if (item.net.isEmpty())
                ++acc.rep.withoutNet;
            if (item.role == QLatin1String("track"))
                ++acc.rep.tracks;
            else if (item.role == QLatin1String("arc"))
                ++acc.rep.arcs;
            else if (item.role == QLatin1String("pad")) {
                ++acc.rep.pads;
                if (layerCount > 1)
                    ++acc.rep.throughPads;
            } else if (item.role == QLatin1String("via"))
                ++acc.rep.vias;
            else if (item.role == QLatin1String("fill"))
                ++acc.rep.fills;
            else if (item.role == QLatin1String("region"))
                ++acc.rep.regions;
            acc.rep.grossVolumeMm3 += film;
            FamAcc& fam = famAcc[layer][item.role];
            ++fam.objects;
            if (!consumed) {
                ++fam.solids;
                addBox(fam.box, solid);
            }
            fam.gross += film;
            if (!consumed) {
                auto& faces = acc.faces;
                const auto it = facesOfLayer.find(layer);
                if (it != facesOfLayer.end())
                    faces.insert(faces.end(), it->second.begin(), it->second.end());
            }
        }
    }

    // ------------------------------------------------------ the layer's union
    for (auto& entry : accs) {
        LayerAcc& acc = entry.second;
        CopperLayerReport& rep = acc.rep;
        for (const auto& fam : famAcc[entry.first]) {
            CopperFamilyRow row;
            row.layer = entry.first;
            row.role = fam.first;
            row.objects = fam.second.objects;
            row.solids = fam.second.solids;
            row.grossVolumeMm3 = fam.second.gross;
            row.box = boxFrom(fam.second.box);
            rep.families.push_back(row);
        }
        // The cut-outs this layer's islands actually received.
        for (const Item& item : items)
            if (item.role == QLatin1String("region") && item.code == entry.first)
                rep.cutOuts += int(item.profile.holes.size());
        if (rep.frame.thicknessMm <= kEpsilon) {
            rep.unionError = QStringLiteral("the stack places no thickness here");
        } else if (options.unionArea && !acc.faces.empty()) {
            try {
                if (acc.faces.size() == 1) {
                    rep.unionAreaMm2 = surfaceAreaOf(acc.faces.front());
                } else {
                    TopTools_ListOfShape args;
                    TopTools_ListOfShape tools;
                    args.Append(acc.faces.front());
                    for (size_t i = 1; i < acc.faces.size(); ++i)
                        tools.Append(acc.faces[i]);
                    BRepAlgoAPI_Fuse fuse;
                    fuse.SetArguments(args);
                    fuse.SetTools(tools);
                    fuse.SetRunParallel(false);
                    fuse.Build();
                    if (!fuse.IsDone())
                        rep.unionError = QStringLiteral("the layer's faces do not fuse");
                    else
                        rep.unionAreaMm2 = surfaceAreaOf(fuse.Shape());
                }
            } catch (const Standard_Failure& f) {
                rep.unionError = QStringLiteral("OpenCASCADE refused the layer's fusion: %1")
                                     .arg(QString::fromUtf8(f.GetMessageString()));
            }
            if (rep.unionError.isEmpty()) {
                double sum = 0.0;
                for (const TopoDS_Shape& f : acc.faces)
                    sum += surfaceAreaOf(f);
                if (rep.unionAreaMm2 > sum * (1.0 + 1e-6) + 1e-9)
                    rep.unionError = QStringLiteral("the fused area (%1 mm2) is larger than the "
                                                    "sum of its parts (%2 mm2)")
                                         .arg(rep.unionAreaMm2, 0, 'f', 4)
                                         .arg(sum, 0, 'f', 4);
                if (rep.unionAreaMm2 <= 0.0)
                    rep.unionError = QStringLiteral("the fused area is zero");
            }
        }
        rep.unionVolumeMm3 = rep.unionAreaMm2 * rep.frame.thicknessMm;
        rep.box = boxFrom(acc.box);
        r.grossVolumeMm3 += rep.grossVolumeMm3;
        r.unionVolumeMm3 += rep.unionVolumeMm3;
        r.layerRows.push_back(rep);
    }
    std::sort(r.layerRows.begin(), r.layerRows.end(),
              [](const CopperLayerReport& a, const CopperLayerReport& b) {
                  return a.frame.layer < b.frame.layer;
              });
    r.layers = int(r.layerRows.size());
    r.overlapVolumeMm3 = r.grossVolumeMm3 - r.unionVolumeMm3;
    r.box = boxFrom(copperBox);

    // ------------------------------------------------------------- the refusals
    for (const auto& entry : offCopper)
        r.notOnCopperDetail << QStringLiteral("%1: %2 object(s) — a drawing on a non-copper "
                                              "layer, not copper")
                                   .arg(entry.first)
                                   .arg(entry.second);
    for (const auto& entry : refusesByReason)
        r.refusedDetail << QStringLiteral("%1: %2 object(s)").arg(entry.first).arg(entry.second);
    if (!refuseNames.isEmpty())
        r.refusedDetail << QStringLiteral("named: %1").arg(refuseNames.join(QStringLiteral(", ")));

    if (r.notOnCopper > 0)
        r.warnings << QStringLiteral("%1 copper-role object(s) sit on a NON-copper layer (the "
                                     "silkscreens and mechanical layers): they are drawings, not "
                                     "copper, and are NOT extruded — named per role and layer")
                          .arg(r.notOnCopper);
    if (r.orphanHoles > 0)
        r.warnings << QStringLiteral("%1 cut-out ring(s) belong to no pour island on their layer: "
                                     "counted and named, never subtracted from an island that is "
                                     "not theirs")
                          .arg(r.orphanHoles);
    if (r.holesKnown > 0) {
        QStringList per;
        for (const CopperLayerReport& l : r.layerRows)
            if (l.drilled > 0)
                per << QStringLiteral("%1 %2 object(s) / %3 mm2")
                           .arg(l.frame.token)
                           .arg(l.drilled)
                           .arg(l.drillAreaMm2, 0, 'f', 4);
        r.warnings << QStringLiteral("the DRILL is cut: %1 object(s) state one — each barrel loses a "
                                     "cylinder over its whole z-span (%2 mm3 in all) and each "
                                     "layer's film loses the disc (%3) — the areas and volumes "
                                     "reported here are the copper that is really there, not an "
                                     "upper bound")
                          .arg(r.holesKnown)
                          .arg(r.drillVolumeMm3, 0, 'f', 4)
                          .arg(per.join(QStringLiteral(", ")));
        if (r.consumedByDrill > 0)
            r.warnings << QStringLiteral("%1 object(s) state a hole at least as wide as their "
                                         "copper — nothing of them is left, so NO solid is added: "
                                         "the layer still counts them (the file flashes them) and "
                                         "the copper they own is zero: %2")
                              .arg(r.consumedByDrill)
                              .arg(r.consumedDetail.join(QStringLiteral(", ")));
    } else {
        int pads = 0, vias = 0;
        for (const Item& item : items) {
            if (item.role == QLatin1String("pad"))
                ++pads;
            else if (item.role == QLatin1String("via"))
                ++vias;
        }
        if (pads + vias > 0)
            r.warnings << QStringLiteral("the document states NO drill on any of its %1 pad(s) and "
                                         "%2 via(s) (`pcb.drill` absent): every pad and via is "
                                         "extruded SOLID, so its copper is an upper bound wherever "
                                         "a drilled hole is")
                              .arg(pads)
                              .arg(vias);
    }
    for (const QString& note : r.stack.notes)
        if (!r.warnings.contains(note))
            r.warnings << note;
    r.ok = true;
    return r;
}

} // namespace pcb
} // namespace viki
