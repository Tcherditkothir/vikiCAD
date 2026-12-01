#include "Polygon.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepGProp.hxx>
#include <BRepTools.hxx>
#include <BRepTools_WireExplorer.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GCPnts_QuasiUniformDeflection.hxx>
#include <GProp_GProps.hxx>
#include <GeomAbs_CurveType.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pnt.hxx>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "geom/Intersect.h"
#include "pcb/Drc.h"
#include "pcb/Inspect.h"
#include "pcb/LayerTable.h"
#include "render/Primitives.h"

namespace viki {
namespace pcb {
namespace {

// Everything that leaves this module is quantized to a NANOMETRE. Two reasons,
// both measured elsewhere in this tree: the .PcbDoc's own coordinate quantum is
// 1/10 000 mil (2.54e-5 mm), so a nanometre is finer than any real coordinate;
// and a digest of a rebuilt fill is only worth anything if the same question
// asked twice produces the same digits (OCCT answers within its own tolerance,
// never bit-identically).
constexpr double kQuantum = 1e-6;
constexpr double kAreaEps = 1e-7; // mm² — below this a face is a sliver, not copper

Vec2d quant(const Vec2d& p)
{
    const double x = std::round(p.x / kQuantum) * kQuantum;
    const double y = std::round(p.y / kQuantum) * kQuantum;
    return {x == 0.0 ? 0.0 : x, y == 0.0 ? 0.0 : y};
}

double signedArea(const Ring& r)
{
    if (r.size() < 3)
        return 0.0;
    double a = 0.0;
    for (size_t i = 0; i < r.size(); ++i)
        a += r[i].cross(r[(i + 1) % r.size()]);
    return a * 0.5;
}

// Quantized, de-duplicated, collinear points dropped, and rotated so the ring
// STARTS at its lexicographically smallest vertex: two runs that produce the
// same loop must produce the same array, or the idempotence digest would differ
// on a vertex that was merely visited first.
Ring cleanRing(const Ring& in, bool* ok, QString* why = nullptr)
{
    Ring out;
    for (const Vec2d& p : in) {
        const Vec2d v = quant(p);
        if (!out.empty() && nearEqual(out.back(), v, kQuantum * 0.5))
            continue;
        out.push_back(v);
    }
    if (out.size() >= 2 && nearEqual(out.front(), out.back(), kQuantum * 0.5))
        out.pop_back();

    bool again = true;
    while (again && out.size() > 3) {
        again = false;
        for (size_t i = 0; i < out.size(); ++i) {
            const Vec2d& a = out[(i + out.size() - 1) % out.size()];
            const Vec2d& b = out[i];
            const Vec2d& c = out[(i + 1) % out.size()];
            const Vec2d ab = b - a;
            const Vec2d bc = c - b;
            if (std::fabs(ab.cross(bc)) <= 1e-12 * std::max(1.0, ab.length() * bc.length())
                && ab.dot(bc) > 0.0) {
                out.erase(out.begin() + std::ptrdiff_t(i));
                again = true;
                break;
            }
        }
    }

    if (out.size() < 3) {
        if (ok)
            *ok = false;
        if (why)
            *why = QStringLiteral("a contour needs at least 3 distinct vertices (got %1)")
                       .arg(out.size());
        return out;
    }
    if (std::fabs(signedArea(out)) <= kAreaEps) {
        if (ok)
            *ok = false;
        if (why)
            *why = QStringLiteral("the contour encloses no area");
        return out;
    }

    // Canonical start: after this, the same loop is the same array.
    size_t best = 0;
    for (size_t i = 1; i < out.size(); ++i) {
        if (out[i].x < out[best].x
            || (out[i].x == out[best].x && out[i].y < out[best].y))
            best = i;
    }
    std::rotate(out.begin(), out.begin() + std::ptrdiff_t(best), out.end());
    if (signedArea(out) < 0.0)
        std::reverse(out.begin(), out.end()); // CCW, the pour convention
    if (ok)
        *ok = true;
    return out;
}

// ------------------------------------------------------------- OCCT scaffolding

Vec2d fromPnt(const gp_Pnt& p)
{
    return {p.X(), p.Y()};
}

TopoDS_Wire wireFromRing(const Ring& r)
{
    BRepBuilderAPI_MakePolygon poly;
    for (const Vec2d& p : r)
        poly.Add(gp_Pnt(p.x, p.y, 0.0));
    poly.Close();
    return poly.Wire();
}

TopoDS_Face faceFromRing(const Ring& r)
{
    if (r.size() < 3)
        return TopoDS_Face();
    try {
        BRepBuilderAPI_MakeFace mf(wireFromRing(r), Standard_True);
        if (!mf.IsDone())
            return TopoDS_Face();
        return mf.Face();
    } catch (const Standard_Failure&) {
        return TopoDS_Face();
    }
}

TopoDS_Face faceFromRingAndHoles(const Ring& outer, const std::vector<Ring>& holes)
{
    if (outer.size() < 3)
        return TopoDS_Face();
    try {
        BRepBuilderAPI_MakeFace mf(wireFromRing(outer), Standard_True);
        if (!mf.IsDone())
            return TopoDS_Face();
        for (const Ring& h : holes) {
            if (h.size() < 3)
                continue;
            // AN INNER WIRE HAS TO RUN THE OTHER WAY: MakeFace does not fix the
            // orientation, and a cut-out added the way its own ring is written
            // gives a face OCCT reads as SOLID where the hole is — measured here
            // (issue #17): a zone inside an imported pour's cut-out was refused as
            // "the contour covers region of net GND".
            TopoDS_Wire hw = wireFromRing(h);
            hw.Reverse();
            mf.Add(hw);
        }
        if (!mf.IsDone())
            return TopoDS_Face();
        return mf.Face();
    } catch (const Standard_Failure&) {
        return TopoDS_Face();
    }
}

// A disc as a CIRCUMSCRIBED polygon: every vertex sits on the circle and the
// flat sides cut the corners of the round footprint, so the shape never reaches
// inside the true disc — an obstacle is therefore never under-covered, and a fill
// cut against it is never given less clearance than the rule demands.
Ring discRing(const Vec2d& c, double r, int sides = 48)
{
    Ring out;
    if (r <= 0.0)
        return out;
    const double rr = r / std::cos(M_PI / double(sides));
    out.reserve(size_t(sides));
    for (int i = 0; i < sides; ++i)
        out.push_back(quant(c + Vec2d::polar(rr, 2.0 * M_PI * double(i) / double(sides))));
    return out;
}

// A round-capped capsule around (a,b): the exact footprint of a Gerber stroke of
// width 2r, and — with r = the clearance — the exact Minkowski sum of the
// segment with a disc of that radius (i.e. everything within the clearance of
// the segment). Same circumscribed-arc rule as discRing.
Ring capsuleRing(const Vec2d& a, const Vec2d& b, double r, int arcSegs = 12)
{
    if (r <= 0.0)
        return {};
    const Vec2d d = b - a;
    if (d.lengthSq() <= 1e-18)
        return discRing(a, r);
    const double ang = std::atan2(d.y, d.x);
    const double rr = r / std::cos(M_PI / (2.0 * double(arcSegs)));
    Ring out;
    out.reserve(size_t(2 * arcSegs + 4));
    out.push_back(quant(a + Vec2d::polar(rr, ang + M_PI / 2.0)));
    out.push_back(quant(b + Vec2d::polar(rr, ang + M_PI / 2.0)));
    for (int i = 1; i <= arcSegs; ++i) // cap at b, sweeping through the tip
        out.push_back(quant(b + Vec2d::polar(rr, ang + M_PI / 2.0 - M_PI * double(i) / arcSegs)));
    out.push_back(quant(a + Vec2d::polar(rr, ang - M_PI / 2.0)));
    for (int i = 1; i < arcSegs; ++i) // cap at a
        out.push_back(quant(a + Vec2d::polar(rr, ang - M_PI / 2.0 - M_PI * double(i) / arcSegs)));
    return out;
}

double shapeArea(const TopoDS_Shape& s)
{
    if (s.IsNull())
        return 0.0;
    try {
        GProp_GProps props;
        BRepGProp::SurfaceProperties(s, props);
        return std::fabs(props.Mass());
    } catch (const Standard_Failure&) {
        return 0.0;
    }
}

TopoDS_Shape cut(const TopoDS_Shape& base, const std::vector<TopoDS_Shape>& tools)
{
    if (base.IsNull() || tools.empty())
        return base;
    // ONE TOOL AT A TIME (PCB-POURS-B). The tools are OVERLAPPING faces by
    // construction — an obstacle's own face plus one capsule per edge, all grown
    // by the clearance — and handing OCCT a compound of overlapping faces to cut
    // in one operation leaves RESIDUE where a tool crosses the base's boundary
    // near a corner: measured on S5M0PCBA1, a fill that keeps copper 0.0500 mm
    // from a track where the rule asks 0.1016 mm (the DRC named it — see
    // docs/DEVLOG.md, 2026-11-30). Subtracting the tools one by one is the same
    // boolean asked the robust way: each cut is a single face against a single
    // face, and the intermediate result is always a valid region.
    TopoDS_Shape result = base;
    int n = 0;
    for (const TopoDS_Shape& t : tools) {
        if (t.IsNull())
            continue;
        ++n;
        try {
            BRepAlgoAPI_Cut op(result, t);
            if (!op.IsDone() || op.Shape().IsNull())
                return TopoDS_Shape(); // the caller reports it; never a silent "empty"
            result = op.Shape();
            if (result.IsNull())
                return TopoDS_Shape();
        } catch (const Standard_Failure&) {
            return TopoDS_Shape();
        }
    }
    if (n == 0)
        return base;
    return result;
}

double commonArea(const TopoDS_Shape& a, const TopoDS_Shape& b)
{
    if (a.IsNull() || b.IsNull())
        return 0.0;
    try {
        BRepAlgoAPI_Common op(a, b);
        if (!op.IsDone() || op.Shape().IsNull())
            return 0.0;
        return shapeArea(op.Shape());
    } catch (const Standard_Failure&) {
        return 0.0;
    }
}

// Does `shape` come within `tol` of `other`? Used for "this island touches
// copper of its own net", which is what makes it a connection rather than an
// orphan.
bool touches(const TopoDS_Shape& a, const TopoDS_Shape& b, double tol)
{
    if (a.IsNull() || b.IsNull())
        return false;
    try {
        BRepExtrema_DistShapeShape d(a, b);
        if (!d.IsDone() || d.NbSolution() < 1)
            return false;
        return d.Value() <= tol;
    } catch (const Standard_Failure&) {
        return false;
    }
}

// One wire of a result face, walked in order and turned back into a ring. Every
// edge here is a straight segment (all the inputs of this module are polygons), so
// the exact vertices are used; a curve would be sampled rather than silently
// straightened.
Ring ringFromWire(const TopoDS_Wire& w)
{
    Ring out;
    try {
        for (BRepTools_WireExplorer we(w); we.More(); we.Next()) {
            const TopoDS_Edge& e = we.Current();
            BRepAdaptor_Curve ac(e);
            std::vector<Vec2d> pts;
            if (ac.GetType() == GeomAbs_Line) {
                pts.push_back(fromPnt(ac.Value(ac.FirstParameter())));
                pts.push_back(fromPnt(ac.Value(ac.LastParameter())));
            } else {
                GCPnts_QuasiUniformDeflection sampler(ac, 0.005);
                if (sampler.IsDone()) {
                    for (int i = 1; i <= sampler.NbPoints(); ++i)
                        pts.push_back(fromPnt(sampler.Value(i)));
                }
            }
            if (we.Orientation() == TopAbs_REVERSED)
                std::reverse(pts.begin(), pts.end());
            for (const Vec2d& p : pts) {
                const Vec2d v = quant(p);
                if (!out.empty() && nearEqual(out.back(), v, kQuantum * 0.5))
                    continue;
                out.push_back(v);
            }
        }
        if (out.size() >= 2 && nearEqual(out.front(), out.back(), kQuantum * 0.5))
            out.pop_back();
    } catch (const Standard_Failure&) {
        out.clear();
    }
    return out;
}

// ------------------------------------------------------------------ copper items

// One copper object of the board, in the shapes a pour has to work with: discs
// (round pads, vias), rings (rectangular pads, fills, pours — with their holes)
// and stroked centerlines (tracks, arcs).
struct Item {
    QString net;
    QString role;
    QString label; // "pad C101.1 of net +3V3"
    QString zone;  // pcb.zone tag; empty for a pour filed under no name
    int layer = 0;

    struct Piece {
        bool disc = false;
        Vec2d center;
        double radius = 0.0;
        Ring ring;
        std::vector<Ring> holes;
    };
    std::vector<Piece> pieces;
    std::vector<std::pair<Vec2d, Vec2d>> segments;
    double segmentRadius = 0.0;

    bool empty() const { return pieces.empty() && segments.empty(); }
};

QString itemLabel(const Entity& e, const QString& role, const QString& net)
{
    const QJsonObject& x = e.extra();
    QString out = role;
    const QString comp = x.value(QStringLiteral("pcb.comp")).toString();
    const QString pad = x.value(QStringLiteral("pcb.pad")).toString();
    if (!comp.isEmpty() && !pad.isEmpty())
        out += QLatin1Char(' ') + comp + QLatin1Char('.') + pad;
    out += net.isEmpty() ? QStringLiteral(" with no net")
                         : QStringLiteral(" of net %1").arg(net);
    return out;
}

bool isRegionRole(const QString& role)
{
    return role == QLatin1String("region") || role == QLatin1String("region_hole");
}

bool isCopperRole(const QString& role)
{
    return role == QLatin1String("pad") || role == QLatin1String("track")
           || role == QLatin1String("arc") || role == QLatin1String("via")
           || role == QLatin1String("fill") || isRegionRole(role);
}

std::vector<Item> collectCopper(const Document& doc)
{
    std::vector<Item> out;
    RenderContext rc;
    rc.chordTolerance = 0.01;
    rc.doc = &doc;
    rc.forHitTest = true;

    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (!isCopperRole(role))
            continue;

        Item it;
        it.role = role;
        it.net = x.value(QStringLiteral("pcb.net")).toString();
        it.zone = x.value(QStringLiteral("pcb.zone")).toString();
        it.layer = x.value(QStringLiteral("pcb.layer")).toInt(0);
        it.label = itemLabel(*e, role, it.net);

        if (const auto* c = dynamic_cast<const CircleEntity*>(e)) {
            Item::Piece pc;
            pc.disc = true;
            pc.center = c->center();
            pc.radius = c->radius();
            it.pieces.push_back(pc);
        } else {
            PrimitiveList list;
            e->buildPrimitives(rc, list);
            for (const StrokePrimitive& s : list.strokes) {
                if (s.points.size() < 2)
                    continue;
                Ring ring;
                for (const Vec2d& p : s.points)
                    ring.push_back(quant(p));
                const bool ringClosed =
                    s.closed
                    || (ring.size() >= 3 && nearEqual(ring.front(), ring.back(), kQuantum * 0.5));
                if (ringClosed && ring.size() >= 2 && nearEqual(ring.front(), ring.back(), kQuantum * 0.5))
                    ring.pop_back();
                if (s.width > 0.0) {
                    const size_t n = ring.size();
                    const size_t segs = ringClosed ? n : n - 1;
                    for (size_t i = 0; i < segs; ++i)
                        it.segments.emplace_back(ring[i], ring[(i + 1) % n]);
                    it.segmentRadius = std::max(it.segmentRadius, s.width / 2.0);
                } else if (ringClosed && ring.size() >= 3) {
                    Item::Piece pc;
                    pc.ring = ring;
                    it.pieces.push_back(pc);
                } else {
                    for (size_t i = 0; i + 1 < ring.size(); ++i)
                        it.segments.emplace_back(ring[i], ring[i + 1]);
                }
            }
        }
        if (!it.empty())
            out.push_back(std::move(it));
    }

    // A pour's cut-outs follow its outline in the file, one `region_hole` record
    // each. They are not obstacles of their own — they are the ABSENCE of the
    // pour above them, so they belong to it as holes, or the fill would be cut
    // twice where the file says there is nothing.
    //
    // A CUT-OUT BELONGS TO THE ISLAND THAT CONTAINS IT, and that is not the same
    // rule as "the first region of the same net before it" — which is what this
    // loop did before issue #17 and what the .PcbDoc's own layout breaks: Z1 is
    // written as its three islands (23, 47 and 577 vertices), THEN its 171
    // cut-outs, so every one of them was filed under the FIRST island, a 1,6 × 2
    // mm speck that contains none of them. `itemShapes` then built a face with
    // 171 foreign inner wires — a pour read as a different shape than the file
    // states, for any engine that reads a pour's MATERIAL through here (the fill
    // engine only uses this for another net's pour, which is why nothing measured
    // it before). The containment test below costs one ray cast per cut-out.
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i].role != QLatin1String("region_hole"))
            continue;
        const auto encloses = [](const Ring& ring, const Vec2d& p) {
            bool in = false;
            for (size_t a = 0, b = ring.size() - 1; a < ring.size(); b = a++) {
                if ((ring[a].y > p.y) != (ring[b].y > p.y)
                    && p.x < (ring[b].x - ring[a].x) * (p.y - ring[a].y) / (ring[b].y - ring[a].y)
                                 + ring[a].x)
                    in = !in;
            }
            return in;
        };
        bool filed = false;
        for (size_t j = 0; j < out.size() && !filed; ++j) {
            if (j == i || out[j].role != QLatin1String("region") || out[j].net != out[i].net
                || out[j].layer != out[i].layer || out[j].pieces.empty()
                || out[j].pieces.front().ring.size() < 3)
                continue;
            for (const Item::Piece& pc : out[i].pieces) {
                if (pc.disc || pc.ring.size() < 3 || !encloses(out[j].pieces.front().ring, pc.ring.front()))
                    continue;
                out[j].pieces.front().holes.push_back(pc.ring);
                filed = true;
            }
        }
        // A cut-out that no island of its net and layer contains is not copper, so
        // it may not be left standing as one: it is filed under the previous island
        // of its net (what this loop always did) and the report's counts still show
        // it. A pour whose cut-outs do not line up is a file defect, not a pour.
        if (!filed) {
            for (size_t j = i; j-- > 0;) {
                if (out[j].role == QLatin1String("region") && out[j].net == out[i].net
                    && out[j].layer == out[i].layer && !out[j].pieces.empty()) {
                    for (const Item::Piece& pc : out[i].pieces)
                        if (!pc.disc && pc.ring.size() >= 3)
                            out[j].pieces.front().holes.push_back(pc.ring);
                    filed = true;
                    break;
                }
            }
        }
        if (filed) {
            out[i].pieces.clear();
            out[i].segments.clear();
        }
    }
    out.erase(std::remove_if(out.begin(), out.end(), [](const Item& it) { return it.empty(); }),
              out.end());
    return out;
}

// The item's material as OCCT faces, grown by `grow` mm on every side.
//
// GROWING IS DONE BY ADDING SHAPES, NEVER BY OFFSETTING A POLYGON: a disc grows
// into a bigger disc, a stroke into a fatter capsule, and a filled ring into
// itself plus a capsule of radius `grow` along every one of its edges. That union
// IS the Minkowski sum of the ring with a disc of radius `grow` (everything within
// `grow` of the ring), which is exactly what a clearance asks for — and it needs
// no offset algorithm that could self-intersect on a concave pour.
std::vector<TopoDS_Shape> itemShapes(const Item& it, double grow)
{
    std::vector<TopoDS_Shape> out;
    for (const Item::Piece& pc : it.pieces) {
        if (pc.disc) {
            const TopoDS_Face f = faceFromRing(discRing(pc.center, pc.radius + grow));
            if (!f.IsNull())
                out.push_back(f);
            continue;
        }
        const TopoDS_Face f = faceFromRingAndHoles(pc.ring, pc.holes);
        if (!f.IsNull())
            out.push_back(f);
        if (grow > 0.0) {
            const auto growRing = [&](const Ring& r) {
                for (size_t i = 0; i < r.size(); ++i) {
                    const TopoDS_Face cap = faceFromRing(capsuleRing(r[i], r[(i + 1) % r.size()], grow));
                    if (!cap.IsNull())
                        out.push_back(cap);
                }
            };
            growRing(pc.ring);
            for (const Ring& h : pc.holes)
                growRing(h);
        }
    }
    for (const auto& s : it.segments) {
        const double r = it.segmentRadius + grow;
        if (r <= 0.0)
            continue; // a zero-width open stroke is a line, not copper
        const TopoDS_Face f = faceFromRing(capsuleRing(s.first, s.second, r));
        if (!f.IsNull())
            out.push_back(f);
    }
    return out;
}

BBox2d ringBox(const Ring& r)
{
    BBox2d box;
    for (const Vec2d& p : r)
        box.expand(p);
    return box;
}

bool boxOverlaps(const BBox2d& a, const BBox2d& b)
{
    if (!a.isValid() || !b.isValid())
        return true;
    return a.intersects(b);
}

BBox2d itemBox(const Item& it)
{
    BBox2d box;
    for (const Item::Piece& pc : it.pieces) {
        if (pc.disc) {
            box.expand(Vec2d{pc.center.x - pc.radius, pc.center.y - pc.radius});
            box.expand(Vec2d{pc.center.x + pc.radius, pc.center.y + pc.radius});
        } else {
            for (const Vec2d& p : pc.ring)
                box.expand(p);
        }
    }
    for (const auto& s : it.segments) {
        box.expand(s.first);
        box.expand(s.second);
    }
    if (box.isValid() && it.segmentRadius > 0.0)
        box = box.inflated(it.segmentRadius);
    return box;
}

// The entity tags a zone is made of.
QString kRole = QStringLiteral("pcb.role");
QString kNet = QStringLiteral("pcb.net");
QString kLayer = QStringLiteral("pcb.layer");
QString kZone = QStringLiteral("pcb.zone");
QString kContour = QStringLiteral("pcb.zone.contour");

QJsonArray ringToJson(const Ring& r)
{
    QJsonArray a;
    for (const Vec2d& p : r)
        a.append(QJsonArray{p.x, p.y});
    return a;
}

Ring ringFromJson(const QJsonValue& v)
{
    Ring out;
    for (const QJsonValue& e : v.toArray()) {
        const QJsonArray pa = e.toArray();
        if (pa.size() < 2)
            continue;
        out.push_back(quant({pa.at(0).toDouble(), pa.at(1).toDouble()}));
    }
    return out;
}

Ring entityRing(const Entity& e)
{
    Ring out;
    if (const auto* p = dynamic_cast<const PolylineEntity*>(&e)) {
        for (const PolyVertex& v : p->vertices())
            out.push_back(quant(v.pos));
    } else if (const auto* c = dynamic_cast<const CircleEntity*>(&e)) {
        out = discRing(c->center(), c->radius());
    }
    return out;
}

struct ZoneEntity {
    EntityId id = kInvalidEntityId;
    QString role;
    Ring ring;
};

std::vector<ZoneEntity> zoneEntityList(const Document& doc, const QString& zone)
{
    std::vector<ZoneEntity> out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(kZone).toString() != zone)
            continue;
        out.push_back(ZoneEntity{id, e->extra().value(kRole).toString(), entityRing(*e)});
    }
    return out;
}

// The refusal an imported pour answers when someone tries to drag its outline:
// the outline is ours to read and to name, but its copper is the file's — moving
// a vertex without recomputing the fill would leave the two disagreeing, and
// recomputing it would replace copper the CAM reference already agrees with.
QString importedRefusal(const QString& zone)
{
    return QStringLiteral("zone %1 is a pour imported from the file: its outline is read from the "
                          ".PcbDoc's Polygons6 record, but its FILL is the Regions6 copper the "
                          "file states and is not recomputed here. Moving a vertex would leave "
                          "outline and fill disagreeing (and recomputing the fill would move "
                          "copper the CAM reference already agrees with) — this pour is named and "
                          "measured, not edited")
        .arg(zone);
}

// The fill, written as the entities a pour already is. `changed` says whether
// anything had to move: a zone whose fill is already exactly this is left
// untouched, entity ids and all, so a second REBUILD cannot even churn the undo
// history.
bool writeFill(Document& doc, const QString& zone, const QString& net, int layer,
               const Ring& contour, const std::vector<ZoneIsland>& islands, bool* changed,
               QString* error, EntityId* firstId)
{
    struct Desired {
        QString role;
        Ring ring;
        bool carriesContour = false;
    };
    std::vector<Desired> want;
    for (const ZoneIsland& isl : islands) {
        want.push_back(Desired{QStringLiteral("region"), isl.outer, true});
        for (const Ring& h : isl.holes)
            want.push_back(Desired{QStringLiteral("region_hole"), h, false});
    }
    if (want.empty()) {
        if (error)
            *error = QStringLiteral("the fill is empty — nothing to write");
        return false;
    }

    const std::vector<ZoneEntity> have = zoneEntityList(doc, zone);
    bool same = have.size() == want.size();
    if (same) {
        for (size_t i = 0; i < want.size(); ++i) {
            const Ring a = cleanRing(have[i].ring, nullptr);
            const Ring b = cleanRing(want[i].ring, nullptr);
            if (have[i].role != want[i].role || a.size() != b.size()) {
                same = false;
                break;
            }
            for (size_t k = 0; k < a.size(); ++k)
                if (!nearEqual(a[k], b[k], kQuantum * 0.5)) {
                    same = false;
                    break;
                }
            if (!same)
                break;
        }
    }
    if (same) {
        if (changed)
            *changed = false;
        if (firstId && !have.empty())
            *firstId = have.front().id;
        return true;
    }

    for (const ZoneEntity& ze : have)
        doc.removeEntity(ze.id);

    const LayerId layerId = ensureBoardLayer(doc, layer);
    for (const Desired& d : want) {
        std::vector<PolyVertex> verts;
        verts.reserve(d.ring.size());
        for (const Vec2d& p : d.ring)
            verts.push_back(PolyVertex{p, 0.0});
        auto poly = std::make_unique<PolylineEntity>(std::move(verts), true);
        poly->setLayerId(layerId);
        poly->setExtraValue(kRole, d.role);
        poly->setExtraValue(kNet, net);
        poly->setExtraValue(kLayer, layer);
        poly->setExtraValue(kZone, zone);
        if (d.carriesContour)
            poly->setExtraValue(kContour, ringToJson(contour));
        const EntityId id = doc.addEntity(std::move(poly));
        if (firstId && *firstId == kInvalidEntityId)
            *firstId = id;
    }
    if (changed)
        *changed = true;
    return true;
}

// The net a zone belongs to, from its first entity.
QString zoneProp(const Document& doc, const QString& zone, const QString& key)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(kZone).toString() != zone)
            continue;
        return e->extra().value(key).toString();
    }
    return QString();
}

int nextZoneNumber(const Document& doc)
{
    int best = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString z = e->extra().value(kZone).toString();
        if (z.size() < 2 || z.at(0) != QLatin1Char('Z'))
            continue;
        bool ok = false;
        const int n = z.mid(1).toInt(&ok);
        if (ok)
            best = std::max(best, n);
    }
    return best + 1;
}

// Fill one zone from its contour, writing contour + fill together. Every verb of
// this module funnels here, so "the contour and the fill cannot disagree" is one
// invariant in one place.
ZoneReport applyZone(Document& doc, const ZoneRules& rules, const QString& zone,
                     const QString& net, int layer, const Ring& contourRaw)
{
    ZoneReport rep;
    rep.zone = zone;
    rep.net = net;
    rep.layer = layer;
    rep.digestBefore = netGeometryDigest(doc, net);

    bool okRing = false;
    QString why;
    const Ring contour = cleanRing(contourRaw, &okRing, &why);
    if (!okRing) {
        rep.error = QStringLiteral("zone %1: %2").arg(zone, why);
        rep.digestAfter = rep.digestBefore;
        return rep;
    }
    QString where;
    if (selfIntersects(contour, &where)) {
        rep.error = QStringLiteral("zone %1: the contour crosses itself (%2) — a pour outline has "
                                   "to be a simple closed loop")
                        .arg(zone, where);
        rep.digestAfter = rep.digestBefore;
        return rep;
    }

    const FillResult fill = computeFill(doc, rules, net, layer, contour);
    if (!fill.ok) {
        rep.error = QStringLiteral("zone %1: %2").arg(zone, fill.error);
        rep.messages = fill.notes;
        rep.digestAfter = rep.digestBefore;
        return rep;
    }

    bool changed = false;
    QString writeError;
    EntityId first = kInvalidEntityId;
    if (!writeFill(doc, zone, net, layer, contour, fill.islands, &changed, &writeError, &first)) {
        rep.error = QStringLiteral("zone %1: %2").arg(zone, writeError);
        rep.digestAfter = rep.digestBefore;
        return rep;
    }

    rep.ok = true;
    rep.changed = changed;
    rep.id = first;
    rep.contourVertices = int(contour.size());
    rep.contourArea = std::fabs(signedArea(contour));
    rep.fillArea = fill.area;
    rep.islands = int(fill.islands.size());
    rep.orphans = 0;
    for (const ZoneIsland& isl : fill.islands) {
        rep.holes += int(isl.holes.size());
        if (!isl.connected) {
            ++rep.orphans;
            rep.messages << QStringLiteral("island %1 (%2 mm²) touches no copper of net %3 — kept "
                                           "and named, not deleted")
                                .arg(rep.orphans)
                                .arg(isl.area, 0, 'f', 4)
                                .arg(net);
        }
    }
    rep.messages = fill.notes + rep.messages;
    rep.digestAfter = netGeometryDigest(doc, net);
    return rep;
}

} // namespace

// ------------------------------------------------------------------ the rules

ZoneRules zoneRulesFrom(const Document& doc, bool* hasModel)
{
    ZoneRules out;
    const QJsonObject design = doc.pcbDesign();
    if (hasModel)
        *hasModel = !design.isEmpty();
    if (!design.isEmpty())
        pcbDesignFromJson(design, out.classes, out.rules, out.matrix);
    return out;
}

double ringArea(const Ring& ring)
{
    return signedArea(ring);
}

bool selfIntersects(const Ring& ring, QString* where)
{
    const size_t n = ring.size();
    if (n < 4)
        return false;
    for (size_t i = 0; i < n; ++i) {
        const size_t i2 = (i + 1) % n;
        for (size_t j = i + 1; j < n; ++j) {
            const size_t j2 = (j + 1) % n;
            if (i == j || i2 == j || j2 == i)
                continue;
            std::vector<Vec2d> hits;
            intersectSegSeg(ring[i], ring[i2], ring[j], ring[j2], hits);
            for (const Vec2d& h : hits) {
                if (nearEqual(h, ring[i], 1e-6) || nearEqual(h, ring[i2], 1e-6)
                    || nearEqual(h, ring[j], 1e-6) || nearEqual(h, ring[j2], 1e-6))
                    continue; // a shared endpoint is not a crossing
                if (where) {
                    *where = QStringLiteral("edge %1→%2 crosses edge %3→%4")
                                 .arg(i)
                                 .arg(i2)
                                 .arg(j)
                                 .arg(j2);
                }
                return true;
            }
        }
    }
    return false;
}

// --------------------------------------------------------------------- the fill

FillResult computeFill(const Document& doc, const ZoneRules& rules, const QString& net, int layer,
                       const Ring& contourRaw, FillScope scope)
{
    FillResult res;
    bool okRing = false;
    QString why;
    const Ring contour = cleanRing(contourRaw, &okRing, &why);
    if (!okRing) {
        res.error = why;
        return res;
    }
    QString where;
    if (selfIntersects(contour, &where)) {
        res.error = QStringLiteral("the contour crosses itself (%1)").arg(where);
        return res;
    }

    const TopoDS_Face base = faceFromRing(contour);
    if (base.IsNull()) {
        res.error = QStringLiteral("the contour cannot be turned into a face");
        return res;
    }

    const std::vector<Item> items = collectCopper(doc);
    const BBox2d baseBox = ringBox(contour);

    std::vector<TopoDS_Shape> tools;
    std::vector<Item> own;
    QSet<QString> unanswered;
    int noNet = 0;
    int enclosed = 0;

    for (const Item& it : items) {
        if (!(it.layer == layer || it.layer == 74))
            continue;
        if (it.net.isEmpty()) {
            ++noNet;
            continue; // PCBDRC measures no object without a net; this says so below
        }
        if (it.net == net) {
            own.push_back(it);
            continue;
        }
        // Only what could reach the contour matters; the rest is named by nothing.
        const BBox2d box = itemBox(it);
        const bool near = boxOverlaps(box, baseBox.inflated(2.0));
        if (!near)
            continue;

        const ClearanceRequirement req = requiredClearance(
            rules.classes, rules.rules, rules.matrix, net, QStringLiteral("region"), it.net,
            it.role, layer);
        const double gap = req.answered ? std::max(0.0, req.mm) : 0.0;
        if (!req.answered) {
            const QString key = it.net + QLatin1Char('|') + req.pair;
            if (!unanswered.contains(key)) {
                unanswered.insert(key);
                res.notes << QStringLiteral("no clearance answered for a pour of %1 against %2 on "
                                            "layer %3 (%4) — 0 mm used, said not guessed")
                                 .arg(net, it.net, pcbLayerField(layer), clearanceRequirementText(req));
            }
        }

        const std::vector<TopoDS_Shape> raw = itemShapes(it, 0.0);
        // A contour may not COVER another net's copper when a person drew it over
        // an area they were looking at (FillScope::Zone): the fix is theirs, and a
        // silent clip would decide for them. A POUR is the opposite — its outline
        // is drawn over routed copper on purpose, and enclosing it is the job.
        // Nothing is dropped in either mode: the object is subtracted below, grown
        // by the clearance, and counted.
        if (scope == FillScope::Zone) {
            for (const TopoDS_Shape& s : raw) {
                if (commonArea(base, s) > kAreaEps) {
                    res.error = QStringLiteral("the contour covers %1 — refused (move the outline off "
                                               "that copper, or pour a zone of its net)")
                                    .arg(it.label);
                    return res;
                }
            }
        } else if (!raw.empty()) {
            ++enclosed;
        }
        for (const TopoDS_Shape& s : itemShapes(it, gap))
            tools.push_back(s);
    }

    if (scope == FillScope::Pour && enclosed > 0)
        res.notes << QStringLiteral("the outline encloses %1 copper object(s) of other nets: each is "
                                    "subtracted, grown by the clearance the board states for its "
                                    "pair — a pour's fill is the outline minus what was routed "
                                    "under it")
                         .arg(enclosed);

    if (noNet > 0)
        res.notes << QStringLiteral("%1 copper object(s) carry no net: not measured, as PCBDRC does")
                         .arg(noNet);

    const TopoDS_Shape cut1 = cut(base, tools);
    if (cut1.IsNull()) {
        res.error = QStringLiteral("the clearance subtraction failed (OCCT returned no result)");
        return res;
    }

    // Own copper, for the orphan test: everything of the net except this zone's
    // own fill (an island is a connection only if it reaches copper that already
    // belongs to the net).
    std::vector<TopoDS_Shape> ownShapes;
    for (const Item& it : own) {
        if (!it.zone.isEmpty())
            continue; // the zone's own fill, or a sibling zone of the same pour
        for (const TopoDS_Shape& s : itemShapes(it, 0.0))
            ownShapes.push_back(s);
    }
    BRep_Builder ownBuilder;
    TopoDS_Compound ownComp;
    ownBuilder.MakeCompound(ownComp);
    for (const TopoDS_Shape& s : ownShapes)
        ownBuilder.Add(ownComp, s);

    try {
        for (TopExp_Explorer ex(cut1, TopAbs_FACE); ex.More(); ex.Next()) {
            const TopoDS_Face face = TopoDS::Face(ex.Current());
            const double surface = shapeArea(face);
            if (surface <= kAreaEps)
                continue;
            const TopoDS_Wire outerWire = BRepTools::OuterWire(face);
            ZoneIsland isl;
            isl.outer = cleanRing(ringFromWire(outerWire), nullptr);
            if (isl.outer.size() < 3)
                continue;
            double holesArea = 0.0;
            for (TopExp_Explorer wex(face, TopAbs_WIRE); wex.More(); wex.Next()) {
                const TopoDS_Wire w = TopoDS::Wire(wex.Current());
                if (w.IsSame(outerWire))
                    continue;
                Ring h = cleanRing(ringFromWire(w), nullptr);
                if (h.size() < 3)
                    continue;
                holesArea += std::fabs(signedArea(h));
                isl.holes.push_back(std::move(h));
            }
            // THE ISLAND'S AREA IS ITS RINGS' ARITHMETIC, not OCCT's surface mass
            // minus the cut-outs: `shapeArea` on a face a boolean produced already
            // excludes its inner wires, so subtracting them again counted every
            // cut-out TWICE — measured here (issue #17): a 100 mm² zone with a
            // 6,96 mm² channel reported 86,08 mm² instead of 93,04. A fill with no
            // cut-out was never affected, which is why the card that introduced
            // these reports did not see it.
            isl.area = std::max(0.0, std::fabs(signedArea(isl.outer)) - holesArea);
            isl.connected = ownShapes.empty() ? false : touches(face, ownComp, 1e-6);
            res.area += isl.area;
            res.islands.push_back(std::move(isl));
        }
    } catch (const Standard_Failure&) {
        res.error = QStringLiteral("reading the fill back from OCCT failed");
        return res;
    }

    // Canonical order: the biggest island first, then by position. A digest over
    // the same pour must not depend on the order OCCT happened to emit faces in.
    std::sort(res.islands.begin(), res.islands.end(), [](const ZoneIsland& a, const ZoneIsland& b) {
        if (std::fabs(a.area - b.area) > 1e-9)
            return a.area > b.area;
        if (!a.outer.empty() && !b.outer.empty()) {
            if (a.outer.front().x != b.outer.front().x)
                return a.outer.front().x < b.outer.front().x;
            return a.outer.front().y < b.outer.front().y;
        }
        return false;
    });

    if (res.islands.empty()) {
        res.error = QStringLiteral("nothing is left of the contour once the clearances are taken "
                                   "(0.0000 mm²)");
        return res;
    }
    res.ok = true;
    return res;
}

// ------------------------------------------------------------------ the agreement

namespace {

// Ray casting, the same predicate Route.cpp and Ratsnest.cpp each carry: does
// `ring` enclose `p`?
bool ringEncloses(const Ring& ring, const Vec2d& p)
{
    bool in = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Vec2d& a = ring[i];
        const Vec2d& b = ring[j];
        if ((a.y > p.y) != (b.y > p.y)
            && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            in = !in;
    }
    return in;
}

// A horizontal sweep of a set of rings, EVEN-ODD: islands and their cut-outs in
// one bag, and the copper is what an odd number of rings enclose. That is what
// makes this measure independent of which island a cut-out was filed under — the
// .PcbDoc writes its three islands first and its 171 cut-outs after, so any
// pairwise association would be an assumption, and here there is none.
struct Sweep {
    std::vector<Ring> rings;
    double yLo = 0.0;
    double yHi = 0.0;

    void add(const Ring& r)
    {
        if (r.size() < 3)
            return;
        if (rings.empty()) {
            yLo = yHi = r.front().y;
        }
        for (const Vec2d& p : r) {
            yLo = std::min(yLo, p.y);
            yHi = std::max(yHi, p.y);
        }
        rings.push_back(r);
    }

    // The copper at height `y`, as spans of x, sorted and disjoint.
    std::vector<std::pair<double, double>> spansAt(double y) const
    {
        std::vector<double> xs;
        for (const Ring& r : rings) {
            for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
                const Vec2d& a = r[i];
                const Vec2d& b = r[j];
                if ((a.y > y) != (b.y > y))
                    xs.push_back((b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x);
            }
        }
        std::sort(xs.begin(), xs.end());
        std::vector<std::pair<double, double>> out;
        for (size_t i = 0; i + 1 < xs.size(); i += 2)
            if (xs[i + 1] > xs[i])
                out.emplace_back(xs[i], xs[i + 1]);
        return out;
    }
};

double spanLength(const std::vector<std::pair<double, double>>& s)
{
    double a = 0.0;
    for (const auto& p : s)
        a += p.second - p.first;
    return a;
}

// Length covered by exactly one of the two sets (the symmetric difference), the
// two being sorted and disjoint.
double xorLength(const std::vector<std::pair<double, double>>& a,
                 const std::vector<std::pair<double, double>>& b)
{
    std::vector<std::pair<int, double>> events; // depth change at x
    for (const auto& p : a) {
        events.emplace_back(+1, p.first);
        events.emplace_back(-1, p.second);
    }
    for (const auto& p : b) {
        events.emplace_back(+2, p.first);
        events.emplace_back(-2, p.second);
    }
    std::sort(events.begin(), events.end(),
              [](const auto& l, const auto& r) { return l.second < r.second; });
    double total = 0.0;
    int inA = 0;
    int inB = 0;
    double last = 0.0;
    bool first = true;
    for (const auto& e : events) {
        if (!first && (inA > 0) != (inB > 0))
            total += e.second - last;
        first = false;
        last = e.second;
        if (e.first == 1)
            ++inA;
        else if (e.first == -1)
            --inA;
        else if (e.first == 2)
            ++inB;
        else
            --inB;
    }
    return total;
}

} // namespace

// The instrument (issue #17): what a re-fill would MOVE, measured, before
// anything is written. Both sides are the same kind of object — closed rings on
// the same layer — swept at the same heights, so "the re-fill keeps the file's
// copper" and "it moves 6 % of it" are numbers, not opinions.
//
// THE SWEEP IS 0,01 mm. Two areas of the same rings are then exact to the
// perimeter times half a step (a 2 000 mm perimeter gives ±10 mm², 0,4 % of this
// pour) — coarse enough to be honest about, fine enough to tell "the same fill"
// from "another fill", which differ by hundreds of mm² here.
FillAgreement compareFillToFile(const Document& doc, const ZoneRules& rules, const QString& zone)
{
    constexpr double kStep = 0.01;
    FillAgreement out;
    const Ring contour = zoneContour(doc, zone);
    const QString net = zoneNet(doc, zone);
    const int layer = zoneLayer(doc, zone);
    if (contour.empty()) {
        out.error = QStringLiteral("zone %1 carries no contour: there is nothing to recompute its "
                                   "fill from")
                        .arg(zone);
        return out;
    }
    if (net.isEmpty()) {
        out.error = QStringLiteral("zone %1 carries no net: a pour without a net is not copper this "
                                   "engine can compute")
                        .arg(zone);
        return out;
    }

    // The copper the document holds for that zone, straight from the entities:
    // every `region` is an island, every `region_hole` a cut-out of SOME island.
    Sweep file;
    std::vector<Ring> fileHoles;
    std::vector<Vec2d> ownPads;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString role = e->extra().value(QStringLiteral("pcb.role")).toString();
        const QString eNet = e->extra().value(QStringLiteral("pcb.net")).toString();
        const int eLayer = e->extra().value(QStringLiteral("pcb.layer")).toInt();
        if (eNet == net && role == QLatin1String("pad") && (eLayer == layer || eLayer == 74)) {
            const Ring r = entityRing(*e);
            if (r.size() >= 3)
                ownPads.push_back(Vec2d{(r.front().x + r.back().x) * 0.5,
                                        (r.front().y + r.back().y) * 0.5});
            else if (const auto* c = dynamic_cast<const CircleEntity*>(e))
                ownPads.push_back(c->center());
        }
        if (e->extra().value(QStringLiteral("pcb.zone")).toString() != zone)
            continue;
        const Ring r = entityRing(*e);
        if (r.size() < 3)
            continue;
        file.add(r);
        if (role == QLatin1String("region_hole"))
            fileHoles.push_back(r);
        else if (role == QLatin1String("region"))
            ++out.fileIslands;
    }
    if (file.rings.empty()) {
        out.error = QStringLiteral("the document holds no copper for zone %1").arg(zone);
        return out;
    }
    out.fileHoles = int(fileHoles.size());
    for (const Ring& h : fileHoles) {
        for (const Vec2d& p : ownPads) {
            if (ringEncloses(h, p)) {
                ++out.fileThermalHoles;
                break;
            }
        }
    }

    out.fill = computeFill(doc, rules, net, layer, contour, FillScope::Pour);
    out.notes = out.fill.notes;
    if (!out.fill.ok) {
        out.error = out.fill.error;
        return out;
    }
    out.computedIslands = int(out.fill.islands.size());
    Sweep computed;
    for (const ZoneIsland& isl : out.fill.islands) {
        computed.add(isl.outer);
        out.computedHoles += int(isl.holes.size());
        for (const Ring& h : isl.holes) {
            computed.add(h);
            for (const Vec2d& p : ownPads) {
                if (ringEncloses(h, p)) {
                    ++out.computedThermalHoles;
                    break;
                }
            }
        }
    }

    double fileArea = 0.0;
    double computedArea = 0.0;
    double xorLen = 0.0;
    const double yLo = std::min(file.yLo, computed.yLo);
    const double yHi = std::max(file.yHi, computed.yHi);
    for (double y = yLo + kStep * 0.5; y < yHi; y += kStep) {
        const auto fa = file.spansAt(y);
        const auto ca = computed.spansAt(y);
        fileArea += spanLength(fa) * kStep;
        computedArea += spanLength(ca) * kStep;
        xorLen += xorLength(fa, ca) * kStep;
    }
    out.fileArea = fileArea;
    out.computedArea = computedArea;
    out.xorArea = xorLen;
    out.xorFraction = fileArea > 0.0 ? xorLen / fileArea : 0.0;
    out.ok = true;
    // The numbers ride in the FIELDS (xorArea, xorFraction, fileArea, …): a note
    // that repeated them would be a second place to keep in step, and the command
    // already prints them. What the notes carry is what a field cannot.
    if (out.fileThermalHoles > 0) {
        out.notes << QStringLiteral("%1 of the file's %2 cut-out(s) enclose a pad of net %3 on that "
                                    "layer: they are plane connections (thermal relief / antipad) the "
                                    "file models and this engine does not — a same-net pad is not an "
                                    "obstacle here, so a fill computed here has %4 of them")
                         .arg(out.fileThermalHoles)
                         .arg(out.fileHoles)
                         .arg(net)
                         .arg(out.computedThermalHoles);
    }
    return out;
}

// --------------------------------------------------------------------- the verbs

ZoneReport createZone(Document& doc, const ZoneRules& rules, const QString& net, int layer,
                      const Ring& contour)
{
    ZoneReport rep;
    rep.net = net;
    rep.layer = layer;
    rep.digestBefore = netGeometryDigest(doc, net);

    if (!isCopperLayer(layer)) {
        rep.error = QStringLiteral("layer %1 (%2) is not a copper layer — a zone is copper, so it "
                                   "lives on 1..32")
                        .arg(layer)
                        .arg(pcbLayerField(layer).isEmpty() ? QStringLiteral("unknown")
                                                            : pcbLayerField(layer));
        rep.digestAfter = rep.digestBefore;
        return rep;
    }
    const QStringList nets = netNames(doc);
    if (!nets.contains(net)) {
        rep.error = QStringLiteral("no net named '%1' in this document%2")
                        .arg(net)
                        .arg(nets.isEmpty() ? QStringLiteral(" (it carries no net at all)")
                                            : QStringLiteral(" — known nets: %1")
                                                  .arg(nets.mid(0, 8).join(QLatin1Char(' '))));
        rep.digestAfter = rep.digestBefore;
        return rep;
    }

    const QString zone = QStringLiteral("Z%1").arg(nextZoneNumber(doc));
    rep = applyZone(doc, rules, zone, net, layer, contour);
    return rep;
}

ZoneReport moveVertex(Document& doc, const ZoneRules& rules, const QString& zone, int index,
                      const Vec2d& to)
{
    ZoneReport rep;
    rep.zone = zone;
    const Ring contour = zoneContour(doc, zone);
    const QString net = zoneNet(doc, zone);
    const int layer = zoneLayer(doc, zone);
    if (contour.empty()) {
        rep.error = QStringLiteral("zone %1 has no contour to edit%2")
                        .arg(zone)
                        .arg(zoneEntityList(doc, zone).empty()
                                 ? QStringLiteral(" (no such zone)")
                                 : QStringLiteral(" (its .PcbDoc record stated no ring of straight "
                                                  "lines this document can carry, so the fill is "
                                                  "kept as the file states it)"));
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    if (zoneIsImported(doc, zone)) {
        rep.error = importedRefusal(zone);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    if (index < 0 || index >= int(contour.size())) {
        rep.error = QStringLiteral("zone %1 has %2 vertices (0..%3); vertex %4 does not exist")
                        .arg(zone)
                        .arg(contour.size())
                        .arg(int(contour.size()) - 1)
                        .arg(index);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    Ring edited = contour;
    edited[size_t(index)] = quant(to);
    return applyZone(doc, rules, zone, net, layer, edited);
}

ZoneReport insertVertex(Document& doc, const ZoneRules& rules, const QString& zone, int after,
                        const Vec2d& at)
{
    ZoneReport rep;
    rep.zone = zone;
    const Ring contour = zoneContour(doc, zone);
    const QString net = zoneNet(doc, zone);
    const int layer = zoneLayer(doc, zone);
    if (contour.empty()) {
        rep.error = QStringLiteral("zone %1 has no contour to edit").arg(zone);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    if (zoneIsImported(doc, zone)) {
        rep.error = importedRefusal(zone);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    if (after < -1 || after >= int(contour.size())) {
        rep.error = QStringLiteral("zone %1: INSERT wants the vertex to insert after (-1 = at the "
                                   "end), got %2")
                        .arg(zone)
                        .arg(after);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    Ring edited = contour;
    const size_t pos = after < 0 ? edited.size() : size_t(after) + 1;
    edited.insert(edited.begin() + std::ptrdiff_t(pos), quant(at));
    return applyZone(doc, rules, zone, net, layer, edited);
}

ZoneReport removeVertex(Document& doc, const ZoneRules& rules, const QString& zone, int index)
{
    ZoneReport rep;
    rep.zone = zone;
    const Ring contour = zoneContour(doc, zone);
    const QString net = zoneNet(doc, zone);
    const int layer = zoneLayer(doc, zone);
    if (contour.empty()) {
        rep.error = QStringLiteral("zone %1 has no contour to edit").arg(zone);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    if (zoneIsImported(doc, zone)) {
        rep.error = importedRefusal(zone);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    if (index < 0 || index >= int(contour.size())) {
        rep.error = QStringLiteral("zone %1 has %2 vertices (0..%3); vertex %4 does not exist")
                        .arg(zone)
                        .arg(contour.size())
                        .arg(int(contour.size()) - 1)
                        .arg(index);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    if (contour.size() <= 3) {
        rep.error = QStringLiteral("zone %1 already has 3 vertices — a contour needs at least 3")
                        .arg(zone);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    Ring edited = contour;
    edited.erase(edited.begin() + std::ptrdiff_t(index));
    return applyZone(doc, rules, zone, net, layer, edited);
}

ZoneReport rebuildZone(Document& doc, const ZoneRules& rules, const QString& zone)
{
    ZoneReport rep;
    rep.zone = zone;
    const Ring contour = zoneContour(doc, zone);
    const QString net = zoneNet(doc, zone);
    const int layer = zoneLayer(doc, zone);
    if (zoneIsImported(doc, zone)) {
        // Nothing is wrong here: the pour is named and its outline is known, but
        // its copper is the file's. Saying "kept" is the answer REBUILD gives.
        rep.ok = true;
        rep.changed = false;
        rep.net = net;
        rep.layer = layer;
        rep.contourVertices = int(contour.size());
        rep.contourArea = std::fabs(signedArea(contour));
        rep.digestBefore = netGeometryDigest(doc, net);
        rep.digestAfter = rep.digestBefore;
        rep.messages << QStringLiteral("fill kept as the file states it (Regions6): replayed from "
                                       "the outline it would move copper the CAM reference already "
                                       "agrees with");
        return rep;
    }
    if (contour.empty()) {
        rep.error = QStringLiteral("zone %1 has no contour — its fill is the file's own and is kept "
                                   "as it stands")
                        .arg(zone);
        rep.digestAfter = netGeometryDigest(doc, net);
        return rep;
    }
    return applyZone(doc, rules, zone, net, layer, contour);
}

RebuildReport rebuildZones(Document& doc, const ZoneRules& rules, const QString& net)
{
    RebuildReport out;
    const QStringList names = zoneNames(doc);
    QSet<QString> netsSeen;
    QStringList importedNamedZones;
    for (const QString& zone : names) {
        const QString zoneNetName = zoneNet(doc, zone);
        if (!net.isEmpty() && zoneNetName != net)
            continue;
        if (zoneIsImported(doc, zone)) {
            // Named, outlined, measured — and NOT recomputed: its copper is the
            // file's, and a replayed fill would move a board the CAM reference
            // already agrees with.
            ++out.importedNamed;
            importedNamedZones << zone;
            continue;
        }
        netsSeen.insert(zoneNetName);
        const ZoneReport rep = rebuildZone(doc, rules, zone);
        ++out.zones;
        if (!rep.ok) {
            ++out.refusals;
            out.messages << rep.error;
            continue;
        }
        if (rep.changed)
            ++out.rebuilt;
        else
            ++out.unchanged;
        out.islands += rep.islands;
        out.orphans += rep.orphans;
        out.area += rep.fillArea;
        for (const QString& m : rep.messages)
            out.messages << QStringLiteral("%1: %2").arg(zone, m);
    }
    if (out.importedNamed > 0) {
        out.messages << QStringLiteral("%1 imported pour zone(s) (%2) keep the fill their file "
                                       "states (Regions6). Their outline IS read now — from the "
                                       ".PcbDoc's Polygons6 record — so they can be named, listed "
                                       "and measured; REBUILD still does not replay the fill, "
                                       "because a recomputed fill would move copper the CAM "
                                       "reference already agrees with")
                            .arg(out.importedNamed)
                            .arg(importedNamedZones.join(QLatin1Char(' ')));
    }
    out.importedKept = importedPourCount(doc, net);
    if (out.importedKept > 0) {
        out.messages << QStringLiteral("%1 imported pour(s) keep the fill their file states "
                                       "(Regions6) and carry no outline in this document — their "
                                       "Polygons6 record stated no ring of straight lines this "
                                       "reader can carry, so REBUILD does not touch them")
                            .arg(out.importedKept);
    }

    QStringList nets = netsSeen.values();
    nets.sort();
    out.nets = nets;
    if (net.isEmpty()) {
        const QStringList all = netNames(doc);
        for (const QString& n : all)
            out.digestAfter.insert(n, netGeometryDigest(doc, n));
    } else {
        out.digestAfter.insert(net, netGeometryDigest(doc, net));
    }
    return out;
}

// ------------------------------------------------------------------ addressing

QStringList zoneNames(const Document& doc)
{
    QStringList out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString z = e->extra().value(kZone).toString();
        if (!z.isEmpty() && !out.contains(z))
            out << z;
    }
    std::sort(out.begin(), out.end(), [](const QString& a, const QString& b) {
        const int na = a.mid(1).toInt();
        const int nb = b.mid(1).toInt();
        if (na != nb)
            return na < nb;
        return a < b;
    });
    return out;
}

std::vector<EntityId> zoneEntities(const Document& doc, const QString& zone)
{
    std::vector<EntityId> out;
    for (const ZoneEntity& ze : zoneEntityList(doc, zone))
        out.push_back(ze.id);
    return out;
}

Ring zoneContour(const Document& doc, const QString& zone)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(kZone).toString() != zone)
            continue;
        const QJsonValue v = e->extra().value(kContour);
        if (!v.isArray())
            continue;
        const Ring r = ringFromJson(v);
        if (r.size() >= 3)
            return r;
    }
    return {};
}

int zoneLayer(const Document& doc, const QString& zone)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(kZone).toString() != zone)
            continue;
        return e->extra().value(kLayer).toInt(0);
    }
    return 0;
}

QString zoneNet(const Document& doc, const QString& zone)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(kZone).toString() != zone)
            continue;
        return e->extra().value(kNet).toString();
    }
    return QString();
}

bool zoneIsImported(const Document& doc, const QString& zone)
{
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(kZone).toString() != zone)
            continue;
        return e->extra().value(QStringLiteral("pcb.zone.imported")).toBool();
    }
    return false;
}

int importedPourCount(const Document& doc, const QString& net)
{
    int n = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (!isRegionRole(x.value(kRole).toString()))
            continue;
        if (!x.value(kZone).toString().isEmpty())
            continue;
        if (!net.isEmpty() && x.value(kNet).toString() != net)
            continue;
        ++n;
    }
    return n;
}

QString netGeometryDigest(const Document& doc, const QString& net)
{
    QStringList lines;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(kNet).toString() != net)
            continue;
        if (!isCopperRole(e->extra().value(kRole).toString())
            && e->extra().value(kRole).toString().isEmpty())
            continue;
        lines << QString::fromUtf8(
            QJsonDocument(e->toJson()).toJson(QJsonDocument::Compact));
    }
    lines.sort();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(lines.join(QLatin1Char('\n')).toUtf8());
    return QStringLiteral("sha256:") + QString::fromLatin1(hash.result().toHex());
}

} // namespace pcb
} // namespace viki
