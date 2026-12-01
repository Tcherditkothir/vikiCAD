#include "Polygon.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <utility>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include <Bnd_Box.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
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

// Even-odd point in ring: is `p` inside `ring`? Used to decide WHICH island a
// `region_hole` belongs to — the file lists a zone's regions first and its
// `region_hole` records after, so "the hole follows its island" is not an order
// this reader may assume. Measured on S5M0PCBA1 (PCB-POURS-C): Z1's fill came back
// as 0 + 0 + 171 holes instead of three islands each carrying its own.
bool ringContains(const Ring& ring, const Vec2d& p)
{
    if (ring.size() < 3)
        return false;
    bool in = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Vec2d& a = ring[i];
        const Vec2d& b = ring[j];
        if ((a.y > p.y) != (b.y > p.y)) {
            const double x = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
            if (p.x < x)
                in = !in;
        }
    }
    return in;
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
        // A HOLE MUST RUN THE OTHER WAY ROUND. `cleanRing` turns every ring
        // counter-clockwise, so a hole read back from the document has the SAME
        // orientation as its island — and `MakeFace::Add` then produces a face
        // whose holes are silently NOT subtracted (measured on Z1 of S5M0PCBA1,
        // PCB-POURS-C: face area 4095.84 mm² for a 3021.10 mm² island, and a cut
        // against that face changed nothing at all).
        const bool outerCcw = signedArea(outer) >= 0.0;
        for (const Ring& h : holes) {
            if (h.size() < 3)
                continue;
            Ring hole = h;
            if ((signedArea(hole) >= 0.0) == outerCcw)
                std::reverse(hole.begin(), hole.end());
            mf.Add(wireFromRing(hole));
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

// A tool's extent in the plane. Two shapes whose boxes do not overlap cannot
// overlap, which is all a lot partition needs to know.
struct ShapeBox {
    double x0 = 0.0, y0 = 0.0, x1 = 0.0, y1 = 0.0;
    bool valid = false;
};

ShapeBox boxOf(const TopoDS_Shape& s)
{
    ShapeBox b;
    if (s.IsNull())
        return b;
    try {
        Bnd_Box bb;
        BRepBndLib::Add(s, bb);
        if (bb.IsVoid())
            return b;
        double z0 = 0.0, z1 = 0.0;
        bb.Get(b.x0, b.y0, z0, b.x1, b.y1, z1);
        b.valid = true;
    } catch (const Standard_Failure&) {
        b.valid = false;
    }
    return b;
}

bool boxesOverlap(const ShapeBox& a, const ShapeBox& b)
{
    if (!a.valid || !b.valid)
        return true; // unknown extent: never assume two tools are independent
    return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1;
}

// ---------------------------------------------------------------- the cut engine

// The phase timer helpers live with the measurement hook further down; the lot
// instrumentation below needs them here.
bool fillTimings();
long long msSince(std::chrono::steady_clock::time_point t0);

// How the tools are packed into `BRepAlgoAPI_Cut` calls. The subtraction is the
// same every time — the packing is the only thing that moves — so a proof can
// weigh two engines in ONE binary and ONE run (PCB-FILL-CUT):
//   `multi`      one `Cut` whose TOOL LIST holds every tool — the SAME answer as
//                the lots (OCCT unions a tool list), measured 3× slower;
//   `lots`       the PCB-FILL-SPEED partition: tools whose boxes are disjoint go
//                in one lot, one `Cut` per lot (11 on Z1) — each against a base
//                that has GROWN, the incremental regime this card measured;
//   `sequential` one `Cut` per tool face (PCB-POURS-B).
// The PRODUCT runs the lots, in parallel. The others are harness engines: the
// proof compares digests against them, and none of them is a mode of operation.
// Read at each call, never cached in a `static`: a proof toggles this BETWEEN two
// calls in the same process, and a cached value would compare an engine with
// itself (the exact measurement bug PCB-FILL-ORPHAN paid for).
enum class CutEngine { LotsParallel, Lots, Multi, Sequential };

CutEngine cutEngine()
{
    // The PCB-POURS-B hook wins over everything: it is what the proof sets to build
    // its reference, and an ambient `VIKICAD_FILL_CUT` must not silently make the
    // "sequential" run the new engine (measured: 8 ops on both sides, and the
    // "strictly fewer booleans" assertion failed for the right reason).
    if (qEnvironmentVariableIsSet("VIKICAD_FILL_SEQUENTIAL"))
        return CutEngine::Sequential;
    const QByteArray v = qgetenv("VIKICAD_FILL_CUT");
    if (v == "lots")
        return CutEngine::Lots;
    if (v == "multi")
        return CutEngine::Multi;
    if (v == "sequential")
        return CutEngine::Sequential;
    return CutEngine::LotsParallel;
}

// 12 cores on BigB. `BOPAlgo` runs the pave filler of ONE boolean in parallel;
// the lots stay sequential with respect to each other (each feeds the next).
bool cutParallel(CutEngine engine)
{
    return engine == CutEngine::LotsParallel;
}

// The one place a `Cut` is issued: the engines above differ only in how they pack
// the tools, never in the arithmetic. `false` includes an OCCT refusal; the caller
// decides whether that is fatal or a reason to fall back.
bool cutOnce(const TopoDS_Shape& base, const TopTools_ListOfShape& tools,
             TopoDS_Shape& result, int* ops, bool parallel)
{
    if (ops)
        ++*ops;
    try {
        TopTools_ListOfShape args;
        args.Append(base);
        BRepAlgoAPI_Cut op;
        op.SetArguments(args);
        op.SetTools(tools);
        if (parallel)
            op.SetRunParallel(Standard_True);
        op.Build();
        if (!op.IsDone() || op.Shape().IsNull())
            return false;
        result = op.Shape();
        return !result.IsNull();
    } catch (const Standard_Failure&) {
        return false;
    }
}

TopoDS_Shape cut(const TopoDS_Shape& base, const std::vector<TopoDS_Shape>& tools, int* ops = nullptr)
{
    if (base.IsNull() || tools.empty())
        return base;
    // THE PACKING IS THE COST (PCB-FILL-CUT). The tools are OVERLAPPING faces by
    // construction — an obstacle's own face plus one capsule per edge, all grown by
    // the clearance — and Z1's contour on S5M0PCBA1 carries 1 775 of them. Two
    // one-shot packings were measured, in the same binary and the same run, on that
    // contour, and both are dead:
    //   ONE `Cut` against a COMPOUND of every tool answers in 9 517 ms — and is
    //     WRONG: 832 islands, 3 727.8476 mm² instead of 6 and 3 328.6890, because a
    //     compound of overlapping faces is not their union. That residue is the
    //     PCB-POURS-B story, and it is why the lots exist;
    //   ONE `Cut` whose TOOL LIST holds every tool is RIGHT (digest identical) and
    //     costs 103 533 ms, 3× the lots: a tool list is a union, so OCCT pays the
    //     1 775² tool-tool pairs.
    // The lots keep the tools of a lot pairwise disjoint by BOX, so the boolean has
    // no tool-tool work at all; what is left is the base, which grows (4 770 edges
    // after the first lot). That growth is why the lots run one after the other and
    // why the only lever measured is the parallel pave filler inside each of them.
    std::vector<TopoDS_Shape> kept;
    kept.reserve(tools.size());
    for (const TopoDS_Shape& t : tools) {
        if (t.IsNull())
            continue;
        kept.push_back(t);
    }
    if (kept.empty())
        return base;

    const CutEngine engine = cutEngine();
    if (fillTimings())
        std::fprintf(stdout, "fill-cut engine=%d tools=%zu\n", int(engine), kept.size());
    if (engine == CutEngine::Multi) {
        TopTools_ListOfShape list;
        for (const TopoDS_Shape& t : kept)
            list.Append(t);
        TopoDS_Shape one;
        if (cutOnce(base, list, one, ops, cutParallel(engine)) && !one.IsNull())
            return one;
        // A one-shot packing OCCT refuses falls back to the sequence PCB-POURS-B
        // measured: a faster engine may never turn a computable fill into a
        // refusal. The op counter keeps the failed attempt visible.
    }

    // LOTS OF DISJOINT TOOLS (PCB-FILL-SPEED). Two tools whose boxes do not overlap
    // cannot interact in the boolean, so they may be subtracted together in ONE
    // `Cut` against a compound — same arithmetic (base minus the union of the lot),
    // one operation instead of dozens. The partition is greedy and its order does
    // not matter (each tool joins the first lot that holds nothing it overlaps,
    // otherwise it opens a new lot), so a lot is an independent set of the
    // overlap graph and subtracting the lots one after the other is the union of
    // all tools. `sequential` puts every tool in its own lot.
    std::vector<ShapeBox> boxes;
    boxes.reserve(kept.size());
    for (const TopoDS_Shape& t : kept)
        boxes.push_back(boxOf(t));
    std::vector<std::vector<size_t>> lots;
    const bool sequential = engine == CutEngine::Sequential;
    for (size_t i = 0; i < kept.size(); ++i) {
        if (sequential) {
            lots.push_back({i});
            continue;
        }
        bool placed = false;
        for (std::vector<size_t>& lot : lots) {
            bool clash = false;
            for (const size_t j : lot) {
                if (boxesOverlap(boxes[i], boxes[j])) {
                    clash = true;
                    break;
                }
            }
            if (clash)
                continue;
            lot.push_back(i);
            placed = true;
            break;
        }
        if (!placed)
            lots.push_back({i});
    }

    // The lots are subtracted one after the other, each against what the previous
    // one left: that ORDER is the cost (the base grows, see the card), and a
    // biggest-lot-first reorder was measured at 24,4 s against 22,7 s — no.
    TopoDS_Shape result = base;
    const bool parallel = cutParallel(engine);
    size_t lotIndex = 0;
    for (const std::vector<size_t>& lot : lots) {
        const auto tLot = std::chrono::steady_clock::now();
        TopTools_ListOfShape tool;
        if (lot.size() == 1) {
            tool.Append(kept[lot.front()]);
        } else {
            BRep_Builder builder;
            TopoDS_Compound compound;
            builder.MakeCompound(compound);
            for (const size_t i : lot)
                builder.Add(compound, kept[i]);
            tool.Append(compound);
        }
        TopoDS_Shape next;
        const bool done = cutOnce(result, tool, next, ops, parallel) && !next.IsNull();
        if (done) {
            result = next;
            if (fillTimings()) {
                int edges = 0, faces = 0;
                for (TopExp_Explorer e(result, TopAbs_EDGE); e.More(); e.Next())
                    ++edges;
                for (TopExp_Explorer f(result, TopAbs_FACE); f.More(); f.Next())
                    ++faces;
                std::fprintf(stdout, "fill-cut lot %zu/%zu tools=%zu faces=%d edges=%d ms=%lld\n",
                             lotIndex, lots.size(), lot.size(), faces, edges,
                             msSince(tLot));
                std::fflush(stdout);
            }
            ++lotIndex;
            continue;
        }
        // A lot OCCT refuses falls back to the path PCB-POURS-B measured, one tool
        // at a time: a faster engine may never turn a computable fill into a
        // refusal, and a failure is reported by the caller, never a silent empty.
        for (const size_t i : lot) {
            TopTools_ListOfShape oneTool;
            oneTool.Append(kept[i]);
            if (!cutOnce(result, oneTool, next, ops, parallel) || next.IsNull())
                return TopoDS_Shape();
            result = next;
        }
    }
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

// A pour's own copper: every shape of the net that is not a zone fill, each with
// its own bounding box. THE BOX IS A MAJORANT OF ITS SHAPE, so a shape whose box
// stays farther than the tolerance from an island cannot touch it — dropping it
// cannot change the verdict, only the work. That distinction is the whole point:
// a single distance against one compound of the whole net is quadratic in the
// scene's edges (measured on Z1 of S5M0PCBA1: 121 s of 154 s for six islands,
// PCB-FILL-ORPHAN), while the six answers themselves are trivial.
struct OwnCopper {
    std::vector<TopoDS_Shape> shapes;
    std::vector<BBox2d> boxes; // parallel to `shapes`
    bool empty() const { return shapes.empty(); }
};

// The 2D extent of a planar shape. An invalid box means "unknown", and every
// reader of a box treats that as "cannot rule this shape out".
BBox2d shapeBox(const TopoDS_Shape& s)
{
    BBox2d out;
    if (s.IsNull())
        return out;
    try {
        Bnd_Box b;
        BRepBndLib::Add(s, b, Standard_False);
        if (b.IsVoid())
            return out;
        double x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0;
        b.Get(x0, y0, z0, x1, y1, z1);
        out.expand(Vec2d{x0, y0});
        out.expand(Vec2d{x1, y1});
    } catch (const Standard_Failure&) {
        return BBox2d();
    }
    return out;
}

// An island "touches copper of its own net" at this tolerance; it is the number
// PCB-POURS-B measured orphans with, and it does not move here.
constexpr double kTouchTol = 1e-6;

// Measurement hook (VIKICAD_FILL_TIMINGS=1), kept because the fill is measured in
// phases: "the fill got faster" is a claim a proof has to READ, and the phase that
// costs is never the one you assume (PCB-FILL-SPEED found 78 % of what was left in
// one distance this way).
bool fillTimings()
{
    // Read every time, never cached in a `static`: a proof toggles these hooks
    // BETWEEN two calls in the same process, and a cached value silently makes the
    // "old engine" run the new one (measured: the whole-net orphan test reported
    // 39 ms instead of 122 s, and the verdict comparison passed on a tautology).
    return qEnvironmentVariableIsSet("VIKICAD_FILL_TIMINGS");
}

long long msSince(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - t0)
        .count();
}

// The PCB-POURS-B engine for the orphan test, kept reachable so the two can be
// measured on the SAME board, in the SAME binary, in the SAME run: one distance
// against every shape of the net at once.
bool orphanWholeCompound()
{
    // Same rule as fillTimings(): no `static` cache, or the proof compares an
    // engine against itself.
    return qEnvironmentVariableIsSet("VIKICAD_FILL_ORPHAN_SLOW");
}

// Boxes that cannot rule a shape out: an unknown box keeps its shape.
bool boxOverlaps(const BBox2d& a, const BBox2d& b);

// Ray casting, the same predicate the rest of `pcb/` already uses for "is this
// point inside that copper" (Ratsnest, Route, Gloss each carry their own copy).
bool pointInsideRing(const Ring& r, const Vec2d& p)
{
    if (r.size() < 3)
        return false;
    bool in = false;
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
        const Vec2d& a = r[i];
        const Vec2d& b = r[j];
        if ((a.y > p.y) != (b.y > p.y)
            && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            in = !in;
    }
    return in;
}

// Distance from a point to a closed ring's boundary.
double distanceToRing(const Ring& r, const Vec2d& p)
{
    double best = std::numeric_limits<double>::max();
    for (size_t i = 0, j = r.size() - 1; i < r.size(); j = i++) {
        const Vec2d a = r[j];
        const Vec2d b = r[i];
        const Vec2d ab = b - a;
        const double len2 = ab.dot(ab);
        double t = 0.0;
        if (len2 > 0.0)
            t = std::clamp((p - a).dot(ab) / len2, 0.0, 1.0);
        best = std::min(best, (p - (a + ab * t)).length());
    }
    return best;
}

// How far inside the island a vertex has to sit before it certifies a null
// distance. Above `ringFromWire`'s 0.005 mm sampling deflection and far above
// `kQuantum`, so the certificate never rests on "the inputs are polygons" being
// true: a curved island boundary is re-sampled at 5 µm, which is larger than
// kTouchTol, and a vertex could otherwise be certified from inside a ring the real
// face does not reach. A vertex closer than this simply falls through to the
// distance, which is the exact judge.
constexpr double kCertMargin = 0.01;

// A vertex of `s` inside the island's own region proves the distance is exactly
// ZERO — that point belongs to both shapes — so it is a certificate that can only
// turn a "connected" into a "connected", never the other way. It is what makes the
// big island cheap: a pour plane covers its own net's pads and tracks, so the first
// vertex read is usually already inside, and no distance has to be computed at all.
bool vertexInsideIsland(const TopoDS_Shape& s, const ZoneIsland& isl)
{
    try {
        for (TopExp_Explorer ex(s, TopAbs_VERTEX); ex.More(); ex.Next()) {
            const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(ex.Current()));
            const Vec2d v{p.X(), p.Y()};
            if (!pointInsideRing(isl.outer, v))
                continue;
            bool inHole = false;
            for (const Ring& h : isl.holes) {
                if (pointInsideRing(h, v)) {
                    inHole = true;
                    break;
                }
            }
            if (inHole)
                continue;
            double fromEdge = distanceToRing(isl.outer, v);
            for (const Ring& h : isl.holes)
                fromEdge = std::min(fromEdge, distanceToRing(h, v));
            if (fromEdge > kCertMargin)
                return true;
        }
    } catch (const Standard_Failure&) {
    }
    return false;
}

// Does the island come within kTouchTol of copper of its own net? Three steps, in
// increasing cost, and the answer is the same as one distance against everything:
//   1. the boxes rule shapes out (a box is a MAJORANT of its shape);
//   2. a vertex inside the island's own region certifies a zero distance;
//   3. only what survives both is measured, by BRepExtrema, once, as one compound.
// Measured on Z1 of S5M0PCBA1 (PCB-FILL-ORPHAN): the box alone rules out nothing
// for the big island (its box IS the board), and one distance against 92 shapes
// cost 122 s; the certificate answers it in microseconds.
bool touchesOwn(const TopoDS_Shape& face, const ZoneIsland& isl, const OwnCopper& own,
                size_t* candidates = nullptr, size_t* certified = nullptr)
{
    if (candidates)
        *candidates = 0;
    if (certified)
        *certified = 0;
    if (face.IsNull() || own.empty())
        return false;

    // The PCB-POURS-B engine, kept reachable for measurement: one distance against
    // every shape of the net at once, no box, no certificate.
    if (orphanWholeCompound()) {
        BRep_Builder builder;
        TopoDS_Compound all;
        builder.MakeCompound(all);
        for (const TopoDS_Shape& s : own.shapes)
            builder.Add(all, s);
        if (candidates)
            *candidates = own.shapes.size();
        return touches(face, all, kTouchTol);
    }

    const BBox2d probe = shapeBox(face).inflated(kTouchTol);
    std::vector<size_t> kept;
    kept.reserve(own.shapes.size());
    for (size_t i = 0; i < own.shapes.size(); ++i) {
        if (boxOverlaps(own.boxes[i], probe))
            kept.push_back(i);
    }
    if (candidates)
        *candidates = kept.size();
    if (kept.empty())
        return false;

    for (const size_t i : kept) {
        if (!vertexInsideIsland(own.shapes[i], isl))
            continue;
        if (certified)
            *certified = 1;
        return true;
    }

    BRep_Builder builder;
    TopoDS_Compound near;
    builder.MakeCompound(near);
    for (const size_t i : kept)
        builder.Add(near, own.shapes[i]);
    return touches(face, near, kTouchTol);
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

// The islands a set of cut faces leaves: each FACE is one island, its outer wire
// the outline, every other wire a hole. `own` is the copper of the pour's own net
// that is NOT a zone fill — an island that touches none of it is an orphan (named
// and kept, never deleted). ONE reader for both halves of this module: a fill
// computed from a contour and a fill carved under new copper are read the same way
// or the two would disagree about the same faces.
std::vector<ZoneIsland> islandsFromShape(const TopoDS_Shape& shape, const OwnCopper& own)
{
    std::vector<ZoneIsland> out;
    if (shape.IsNull())
        return out;
    try {
        for (TopExp_Explorer ex(shape, TopAbs_FACE); ex.More(); ex.Next()) {
            const TopoDS_Face face = TopoDS::Face(ex.Current());
            const double outerArea = shapeArea(face);
            if (outerArea <= kAreaEps)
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
            // OUTER MINUS HOLES, from the rings. `shapeArea(face)` already integrates
            // only the trimmed surface (holes excluded), so subtracting the holes from
            // it counted them twice — invisible until a fill could have a hole at all:
            // measured 0.9168 mm² for an island that is 2.4606 mm² (PCB-POURS-C).
            isl.area = std::max(0.0, std::fabs(signedArea(isl.outer)) - holesArea);
            // No own copper at all means every island is an orphan — it reaches
            // nothing. That is the same answer the old `hasOwn && touches(...)` gave,
            // and it is NOT the default `connected = true`.
            const auto tTouch = std::chrono::steady_clock::now();
            size_t candidates = 0;
            size_t certified = 0;
            isl.connected = !own.empty() && touchesOwn(face, isl, own, &candidates, &certified);
            if (fillTimings()) {
                const BBox2d b = shapeBox(face);
                std::fprintf(stdout,
                             "fill-island area=%.4f box=(%.3f,%.3f)-(%.3f,%.3f) holes=%zu "
                             "own=%zu candidates=%zu certified=%zu connected=%d touch_ms=%lld\n",
                             isl.area, b.min.x, b.min.y, b.max.x, b.max.y, isl.holes.size(),
                             own.shapes.size(), candidates, certified, int(isl.connected),
                             msSince(tTouch));
                std::fflush(stdout);
            }
            out.push_back(std::move(isl));
        }
    } catch (const Standard_Failure&) {
        out.clear();
        return out;
    }

    // Canonical order: the biggest island first, then by position. A digest over
    // the same pour must not depend on the order OCCT happened to emit faces in.
    std::sort(out.begin(), out.end(), [](const ZoneIsland& a, const ZoneIsland& b) {
        if (std::fabs(a.area - b.area) > 1e-9)
            return a.area > b.area;
        if (!a.outer.empty() && !b.outer.empty()) {
            if (a.outer.front().x != b.outer.front().x)
                return a.outer.front().x < b.outer.front().x;
            return a.outer.front().y < b.outer.front().y;
        }
        return false;
    });
    return out;
}

// ------------------------------------------------------------------ copper items

// One copper object of the board, in the shapes a pour has to work with: discs
// (round pads, vias), rings (rectangular pads, fills, pours — with their holes)
// and stroked centerlines (tracks, arcs).
struct Item {
    EntityId id = kInvalidEntityId;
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
        it.id = id;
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
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i].role != QLatin1String("region_hole"))
            continue;
        Ring hole;
        for (const Item::Piece& pc : out[i].pieces)
            if (!pc.disc && pc.ring.size() >= 3) {
                hole = pc.ring;
                break;
            }
        if (hole.empty())
            continue;
        // The island that CONTAINS it, not the one before it in file order: the
        // records come regions-first, holes-after (see `ringContains`).
        size_t owner = out.size();
        for (size_t j = 0; j < out.size(); ++j) {
            if (j == i || out[j].role != QLatin1String("region"))
                continue;
            if (out[j].net != out[i].net || out[j].layer != out[i].layer)
                continue;
            if (out[j].pieces.empty())
                continue;
            if (!ringContains(out[j].pieces.front().ring, hole.front()))
                continue;
            owner = j;
            break;
        }
        if (owner == out.size())
            continue; // outside every region of its net: not a hole of anything
        for (const Item::Piece& pc : out[i].pieces)
            if (!pc.disc && pc.ring.size() >= 3)
                out[owner].pieces.front().holes.push_back(pc.ring);
        out[i].pieces.clear();
        out[i].segments.clear();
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

// The net's own copper, as the orphan test wants it: every shape of the net that
// is not a zone fill, each boxed ONCE so the six islands of a fill can rule shapes
// out instead of measuring them. Boxing here rather than per island is what keeps
// the prefilter free: `BRepBndLib::Add` on a face is linear in its edges, while the
// distance it feeds is not.
OwnCopper ownCopperOf(const std::vector<Item>& items, const QString& net)
{
    OwnCopper out;
    for (const Item& it : items) {
        if (it.net != net || !it.zone.isEmpty())
            continue; // the zone's own fill, or a sibling zone of the same pour
        for (const TopoDS_Shape& s : itemShapes(it, 0.0)) {
            out.shapes.push_back(s);
            out.boxes.push_back(shapeBox(s));
        }
    }
    return out;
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
    // A pour that came from a file STAYS imported through an edit. `pcb.zone.imported`
    // is what tells `rebuildZones` that this pour's copper is not recomputed here; a
    // carve that dropped the tag would let the next REBUILD replace the carved fill
    // with one derived from the outline — the carve lost twice (PCB-POURS-EXPORT).
    bool imported = false;
    for (const ZoneEntity& ze : have) {
        const Entity* e = doc.entity(ze.id);
        if (e && e->extra().value(QStringLiteral("pcb.zone.imported")).toBool()) {
            imported = true;
            break;
        }
    }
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
    bool contourWritten = false;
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
        // The contour rides on the FIRST island and nowhere else — the convention
        // the .PcbDoc reader states (test_pcbdoc: "a zone has exactly one outline
        // whatever its number of islands"), so a carved pour reads back with the
        // same tags it was written with.
        if (d.carriesContour && !contourWritten) {
            poly->setExtraValue(kContour, ringToJson(contour));
            contourWritten = true;
        }
        if (imported)
            poly->setExtraValue(QStringLiteral("pcb.zone.imported"), true);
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
                       const Ring& contourRaw)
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
    auto tPhase = std::chrono::steady_clock::now();
    const int objects = int(items.size());
    if (fillTimings())
        std::fprintf(stdout, "fill-phase collectCopper: objects=%d ms=%lld\n", objects,
                     msSince(tPhase));
    tPhase = std::chrono::steady_clock::now();

    std::vector<TopoDS_Shape> tools;
    std::vector<Item> own;
    QSet<QString> unanswered;
    int noNet = 0;
    // Copper of another net that the outline COVERS is carved out of the fill —
    // with the same clearance as everything else — and NAMED. It used to be a
    // refusal ("move the outline off that copper"), which made any real pour
    // plane impossible: a GND plane always sits over pads of other nets (the
    // file's own fill of Z1 on S5M0PCBA1 carries 171 holes for exactly that).
    QStringList carved;
    int carvedCount = 0;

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
        for (const TopoDS_Shape& s : raw) {
            if (commonArea(base, s) > kAreaEps) {
                ++carvedCount;
                if (carved.size() < 8)
                    carved << QStringLiteral("%1 of net %2").arg(it.label, it.net);
                break; // one naming per object, whatever its shape count
            }
        }
        for (const TopoDS_Shape& s : itemShapes(it, gap))
            tools.push_back(s);
    }

    if (carvedCount > 0) {
        QString list = carved.join(QStringLiteral(", "));
        if (carvedCount > carved.size())
            list += QStringLiteral(", +%1 more").arg(carvedCount - carved.size());
        res.notes << QStringLiteral("the outline covers %1 object(s) of another net: %2 — carved "
                                    "out, each grown by the clearance the board states")
                         .arg(carvedCount)
                         .arg(list);
    }
    res.carvedCopper = carvedCount;
    if (noNet > 0)
        res.notes << QStringLiteral("%1 copper object(s) carry no net: not measured, as PCBDRC does")
                         .arg(noNet);

    if (fillTimings())
        std::fprintf(stdout,
                     "fill-phase foreign-scan: tools=%zu own=%zu carved=%d unanswered=%d ms=%lld\n",
                     tools.size(), own.size(), carvedCount, int(unanswered.size()),
                     msSince(tPhase));
    tPhase = std::chrono::steady_clock::now();

    const TopoDS_Shape cut1 = cut(base, tools, &res.booleanOps);
    res.obstacles = int(tools.size());
    if (cut1.IsNull()) {
        res.error = QStringLiteral("the clearance subtraction failed (OCCT returned no result)");
        return res;
    }
    if (fillTimings())
        std::fprintf(stdout, "fill-phase cut: ops=%d ms=%lld\n", res.booleanOps, msSince(tPhase));
    tPhase = std::chrono::steady_clock::now();

    // Own copper, for the orphan test: everything of the net except this zone's
    // own fill (an island is a connection only if it reaches copper that already
    // belongs to the net).
    const OwnCopper ownCopper = ownCopperOf(own, net);

    if (fillTimings())
        std::fprintf(stdout, "fill-phase own-copper: shapes=%zu ms=%lld\n",
                     ownCopper.shapes.size(), msSince(tPhase));
    tPhase = std::chrono::steady_clock::now();

    res.islands = islandsFromShape(cut1, ownCopper);

    if (fillTimings())
        std::fprintf(stdout, "fill-phase islands: islands=%zu ms=%lld\n", res.islands.size(),
                     msSince(tPhase));
    for (const ZoneIsland& isl : res.islands)
        res.area += isl.area;

    if (res.islands.empty()) {
        res.error = QStringLiteral("nothing is left of the contour once the clearances are taken "
                                   "(0.0000 mm²)");
        return res;
    }
    res.ok = true;
    return res;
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

// ------------------------------------------------- carving a pour under new copper

std::vector<ZoneIsland> zoneFillIslands(const Document& doc, const QString& zone)
{
    // A `region` is an island; a `region_hole` belongs to the island that CONTAINS
    // it — never to the one before it in file order, which is regions-first,
    // holes-after (see `ringContains`).
    std::vector<ZoneIsland> out;
    std::vector<Ring> holes;
    for (const ZoneEntity& ze : zoneEntityList(doc, zone)) {
        Ring r = cleanRing(ze.ring, nullptr);
        if (r.size() < 3)
            continue;
        if (ze.role == QLatin1String("region")) {
            ZoneIsland isl;
            isl.outer = std::move(r);
            out.push_back(std::move(isl));
        } else if (ze.role == QLatin1String("region_hole")) {
            holes.push_back(std::move(r));
        }
    }
    for (const Ring& h : holes) {
        for (ZoneIsland& isl : out) {
            if (!ringContains(isl.outer, h.front()))
                continue;
            isl.holes.push_back(h);
            break;
        }
    }
    for (ZoneIsland& isl : out) {
        double holes_ = 0.0;
        for (const Ring& h : isl.holes)
            holes_ += std::fabs(signedArea(h));
        isl.area = std::max(0.0, std::fabs(signedArea(isl.outer)) - holes_);
    }
    return out;
}

CarveReport carvePoursAround(Document& doc, const ZoneRules& rules, EntityId toolId)
{
    CarveReport rep;
    const std::vector<Item> items = collectCopper(doc);
    const Item* tool = nullptr;
    for (const Item& it : items) {
        if (it.id == toolId) {
            tool = &it;
            break;
        }
    }
    if (!tool) {
        rep.error = QStringLiteral("the object to carve around is not a copper object of this "
                                   "document");
        return rep;
    }
    // A BARREL IS COPPER ON EVERY LAYER IT JOINS (PCB-POURS-D). A via is drawn once,
    // on the layer it starts from, but its annulus exists on both layers it joins
    // (`pcb.via_layers`, the same field the DRC and the Gerber projector read). Carving
    // it out of the top fill alone left its bottom annulus sitting inside the pour it
    // lands in — measured: ONE violation `via@NetD10_2 vs pour hole Z2 on layer 32` at
    // 0.0000 mm, on the dive state of `scripts/pcb-activeroute-proof.sh`.
    std::vector<int> toolLayers{tool->layer};
    if (tool->role == QLatin1String("via")) {
        const Entity* te = doc.entity(tool->id);
        const QStringList lr =
            te ? te->extra().value(QStringLiteral("pcb.via_layers")).toString().split(
                     QLatin1Char('-'))
               : QStringList();
        if (lr.size() == 2) {
            const int a = lr.at(0).toInt();
            const int b = lr.at(1).toInt();
            if (isCopperLayer(a) && isCopperLayer(b) && a != b) {
                toolLayers.clear();
                for (int layer = std::min(a, b); layer <= std::max(a, b); ++layer)
                    if (isCopperLayer(layer))
                        toolLayers.push_back(layer);
            }
        }
    }
    for (const QString& zone : zoneNames(doc)) {
        const QString znet = zoneNet(doc, zone);
        const int zlayer = zoneLayer(doc, zone);
        if (znet.isEmpty() || znet == tool->net)
            continue; // same-net copper is a connection, not a clearance question
        bool shared = zlayer == 74;
        for (const int layer : toolLayers)
            if (layer == zlayer || layer == 74)
                shared = true;
        if (!shared)
            continue;
        const Ring contour = zoneContour(doc, zone);
        if (contour.size() < 3) {
            rep.messages << QStringLiteral("%1 has no contour this document carries: its fill is "
                                           "left exactly as it is (a pour whose outline is unknown "
                                           "cannot be carved honestly)")
                                .arg(zone);
            continue;
        }
        const ClearanceRequirement req = requiredClearance(
            rules.classes, rules.rules, rules.matrix, znet, QStringLiteral("region"), tool->net,
            tool->role, zlayer);
        const double gap = req.answered ? std::max(0.0, req.mm) : 0.0;

        const std::vector<ZoneIsland> before = zoneFillIslands(doc, zone);
        if (before.empty()) {
            rep.messages << QStringLiteral("%1: no fill could be read from its entities — nothing "
                                           "to carve")
                                .arg(zone);
            continue;
        }
        const std::vector<TopoDS_Shape> tools = itemShapes(*tool, gap);
        if (tools.empty()) {
            rep.messages << QStringLiteral("%1: the new object has no copper shape to subtract")
                                .arg(zone);
            continue;
        }

        // The pour's own copper, for the orphan test: everything of the net except
        // the fills of any zone (an island only connects if it reaches real copper).
        const OwnCopper ownCopper = ownCopperOf(items, znet);

        std::vector<ZoneIsland> after;
        double beforeArea = 0.0;
        int unreadable = 0;
        for (const ZoneIsland& isl : before) {
            beforeArea += isl.area;
            const TopoDS_Face face = faceFromRingAndHoles(isl.outer, isl.holes);
            if (face.IsNull()) {
                ++unreadable;
                after.push_back(isl);
                continue;
            }
            std::vector<ZoneIsland> pieces = islandsFromShape(cut(face, tools), ownCopper);
            // No piece means the tool ate this island whole — that is a carve too.
            for (ZoneIsland& p : pieces)
                after.push_back(std::move(p));
        }
        double afterArea = 0.0;
        for (const ZoneIsland& isl : after)
            afterArea += isl.area;
        if (unreadable > 0) {
            rep.messages << QStringLiteral("%1: %2 island(s) could not be read back as a face (a "
                                           "hole not sitting cleanly inside its outline) — left "
                                           "exactly as the file states them")
                                .arg(zone)
                                .arg(unreadable);
        }
        if (after.size() == before.size() && std::fabs(beforeArea - afterArea) <= kAreaEps)
            continue; // the tool never reached this pour
        if (after.empty()) {
            rep.messages << QStringLiteral("%1 would be carved away entirely by this copper — the "
                                           "pour is left as it is (a pour with no copper left is "
                                           "not a pour)")
                                .arg(zone);
            continue;
        }
        bool changed = false;
        QString why;
        if (!writeFill(doc, zone, znet, zlayer, contour, after, &changed, &why, nullptr)) {
            rep.messages << QStringLiteral("%1 could not be rewritten: %2").arg(zone, why);
            continue;
        }
        if (!changed)
            continue;
        CarveReport::Carved snap;
        snap.zone = zone;
        snap.net = znet;
        snap.layer = zlayer;
        snap.contour = contour;
        snap.islands = before;
        rep.undo.push_back(std::move(snap));
        ++rep.zones;
        rep.objects += int(after.size());
        rep.removed += beforeArea - afterArea;
        int holes = 0;
        int orphans = 0;
        for (const ZoneIsland& isl : after) {
            holes += int(isl.holes.size());
            if (!isl.connected)
                ++orphans;
        }
        const QString how = req.answered
                                ? QStringLiteral("the %1 mm the %2 rule asks for").arg(gap, 0, 'f', 4)
                                      .arg(req.rule)
                                : QStringLiteral("0 mm (no rule answered — said, not guessed)");
        const QString orphanNote =
            orphans > 0 ? QStringLiteral(" — %1 orphan(s) kept and named, not deleted").arg(orphans)
                        : QString();
        rep.messages << QStringLiteral("carved %1 mm² out of pour %2 (%3, %4) by %5: %6 island(s), "
                                       "%7 hole(s)%8")
                            .arg(beforeArea - afterArea, 0, 'f', 4)
                            .arg(zone)
                            .arg(znet)
                            .arg(pcbLayerField(zlayer))
                            .arg(how)
                            .arg(after.size())
                            .arg(holes)
                            .arg(orphanNote);
    }
    rep.ok = true;
    return rep;
}

void restoreCarves(Document& doc, const CarveReport& rep)
{
    for (const CarveReport::Carved& c : rep.undo) {
        bool changed = false;
        QString why;
        writeFill(doc, c.zone, c.net, c.layer, c.contour, c.islands, &changed, &why, nullptr);
    }
}

bool pourCanBeCarved(const Document& doc, EntityId id, QString* why)
{
    const Entity* e = doc.entity(id);
    if (!e) {
        if (why)
            *why = QStringLiteral("the object is no longer in the document");
        return false;
    }
    const QString role = e->extra().value(kRole).toString();
    if (!isRegionRole(role)) {
        if (why)
            *why = QStringLiteral("it is not a pour");
        return false;
    }
    const QString zone = e->extra().value(kZone).toString();
    if (zone.isEmpty()) {
        if (why)
            *why = QStringLiteral("this pour carries no name in the document, so its outline "
                                  "cannot be addressed and nothing may be carved out of it");
        return false;
    }
    if (zoneContour(doc, zone).size() < 3) {
        if (why)
            *why = QStringLiteral("pour %1 has no outline this document carries, so a carve "
                                  "would leave fill and outline disagreeing")
                        .arg(zone);
        return false;
    }
    return true;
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
