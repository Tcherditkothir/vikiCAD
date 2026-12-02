#include "KicadModBlock.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include <QJsonArray>
#include <QJsonObject>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/FootprintLib.h"
#include "pcb/PadStack.h"

namespace viki {
namespace {

constexpr double kDegToRad = M_PI / 180.0;
constexpr int kArcSegments = 16;   // the reader's own approximation (PcbDocIo.cpp)
constexpr int kCircleSegments = 32;

void tagLayerAndRole(Entity& e, int layer, const char* role)
{
    // The tag the pour reads to put the entity on a board layer: an INT, not a
    // string (pcb/FootprintLib.cpp insertFootprint reads it with toInt()).
    e.setExtraValue(QStringLiteral("pcb.role"), QString::fromLatin1(role));
    e.setExtraValue(QStringLiteral("pcb.layer"), layer);
}

void tagKicadLayer(Entity& e, const QString& name)
{
    if (!name.isEmpty())
        e.setExtraValue(QStringLiteral("pcb.kicad_layer"), name);
}

void addPolyline(BlockDef& block, const std::vector<Vec2d>& pts, bool closed, double width,
                 int layer, const char* role, const QString& kicadLayer, KicadModBlockResult& res)
{
    if (pts.size() < 2)
        return;
    std::vector<PolyVertex> verts;
    verts.reserve(pts.size());
    for (const Vec2d& p : pts)
        verts.push_back(PolyVertex{p, 0.0});
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), closed);
    if (width > 0.0)
        poly->setWidth(width);
    tagLayerAndRole(*poly, layer, role);
    tagKicadLayer(*poly, kicadLayer);
    block.entities.push_back(std::move(poly));
    ++res.strokes;
}

// The corner radius of a round rect, in millimetres. KiCad's ratio is relative
// to the SHORT side (its own definition), which is what tells a stadium from a
// squared rectangle.
double cornerRadius(const KicadModPad& p)
{
    return p.roundrectRatio * std::min(p.size.x, p.size.y);
}

} // namespace

KicadModBlockResult buildKicadModBlock(const KicadModFootprint& fp, BlockDef& block)
{
    KicadModBlockResult res;
    block.entities.clear();
    block.meta = QJsonObject();

    const QString name = fp.name.trimmed();
    if (name.isEmpty()) {
        res.error = QStringLiteral("the footprint states no name: a block cannot be named after it");
        return res;
    }
    block.name = name;
    // A library footprint's anchor IS the origin, and the reader refused a file
    // that stated a placement — so the base point is the origin by construction.
    block.basePoint = Vec2d{0.0, 0.0};

    // ------------------------------------------------------------------ pads
    int throughPads = 0;
    double largestHole = 0.0;
    for (const KicadModPad& p : fp.pads) {
        pcb::PadShape shape = pcb::PadShape::Rect;
        switch (p.shape) {
        case KicadPadShape::Rect:
            shape = pcb::PadShape::Rect;
            break;
        case KicadPadShape::Circle:
            shape = pcb::PadShape::Circle;
            break;
        case KicadPadShape::Oval:
            shape = pcb::PadShape::Oval;
            break;
        case KicadPadShape::RoundRect: {
            const double r = cornerRadius(p);
            const double half = 0.5 * std::min(p.size.x, p.size.y);
            if (r >= half - 1e-9) {
                // A round rect with a radius of half the short side IS a
                // stadium: carrying it as an oval is exact, not an approximation.
                shape = pcb::PadShape::Oval;
            } else if (r <= 1e-9) {
                shape = pcb::PadShape::Rect;
            } else {
                shape = pcb::PadShape::Rect;
                ++res.squarishPads;
            }
            break;
        }
        case KicadPadShape::Trapezoid:
            res.error = QStringLiteral("pad '%1' is a trapezoid, and the document states no "
                                       "trapezoid pad — refused rather than squared")
                            .arg(p.number);
            return res;
        }

        const pcb::PadGeometry g = pcb::padGeometry(
            p.position, pcb::PadSize{p.size.x, p.size.y}, p.rotationDeg * kDegToRad, shape);

        // The layer the copper lives on. A pad on every copper layer (74) is a
        // through-hole pad, exactly as Altium states it.
        const int layer = p.copperLayer > 0 ? p.copperLayer : fp.referenceLayer();

        std::unique_ptr<Entity> e;
        if (g.circle) {
            e = std::make_unique<CircleEntity>(g.centre, g.radius);
        } else {
            std::vector<PolyVertex> verts;
            verts.reserve(g.outline.size());
            for (const Vec2d& v : g.outline)
                verts.push_back(PolyVertex{v, 0.0});
            e = std::make_unique<PolylineEntity>(std::move(verts), true);
        }
        e->setExtraValue(QStringLiteral("pcb.pad"), p.number);
        tagLayerAndRole(*e, layer, "pad");
        // THE DRILL (card LIB-6): a `.kicad_mod` STATES it, and the document
        // model has no hole of its own — so it rides beside the drawn outline as
        // `pcb.hole` (mm). An oval drill is carried by its WIDER axis: the value
        // is the one a "does it fit inside the copper" control must not exceed.
        double drill = 0.0;
        if (p.hasDrill())
            drill = std::max(p.drillX, p.drillY);
        if (drill > 0.0)
            e->setExtraValue(QLatin1String(pcb::kPadHoleKey), drill);
        // THE PLATED STATE (card LIB-9). KiCad names it in the pad's KIND:
        // `np_thru_hole` is the pad that carries no copper ring, and every other
        // kind (`thru_hole`, `smd`, `connect` — a PLATED connection between
        // copper layers) is plated. Written from that vocabulary, as "1"/"0".
        e->setExtraValue(QLatin1String(pcb::kPadPlatedKey),
                         p.kind == KicadPadKind::NpThroughHole ? QStringLiteral("0")
                                                               : QStringLiteral("1"));
        block.entities.push_back(std::move(e));
        ++res.pads;
        if (p.hasDrill()) {
            ++throughPads;
            largestHole = std::max(largestHole, drill);
        }
    }
    if (res.squarishPads > 0) {
        res.notes << QStringLiteral("%1 round-rect pad(s) carried as RECTANGLES: the document "
                                    "states no corner radius, and squaring the corners is the rule "
                                    "io/PcbDocIo.cpp already applies to Altium's rounded pads")
                         .arg(res.squarishPads);
    }
    if (throughPads > 0) {
        res.notes << QStringLiteral("%1 through-hole pad(s), largest drill %2 mm: carried as the pad "
                                    "tag '%3' (mm) — the drawn entity is still only the outline")
                         .arg(throughPads)
                         .arg(largestHole, 0, 'f', 3)
                         .arg(QLatin1String(pcb::kPadHoleKey));
    }

    // -------------------------------------------------------------- graphics
    int noLayerCode = 0;
    for (const KicadModGraphic& g : fp.graphics) {
        switch (g.kind) {
        case KicadGraphicKind::Line:
            addPolyline(block, g.pts, false, g.width, g.layer, "track", g.layerName, res);
            break;
        case KicadGraphicKind::Arc: {
            if (g.pts.size() != 3)
                continue;
            // Three points describe the arc; the polyline approximates it with
            // the reader's own count, so a KiCad arc and an Altium arc become
            // the same entity.
            const Vec2d& p0 = g.pts[0];
            const Vec2d& p1 = g.pts[1];
            const Vec2d& p2 = g.pts[2];
            const Vec2d a = p1 - p0;
            const Vec2d b = p2 - p1;
            const double cross = a.x * b.y - a.y * b.x;
            if (std::abs(cross) < 1e-12)
                continue; // three collinear points are not an arc
            // Centre of the circle through the three points.
            const double d = 2.0 * (p0.x * (p1.y - p2.y) + p1.x * (p2.y - p0.y)
                                    + p2.x * (p0.y - p1.y));
            const double s0 = p0.x * p0.x + p0.y * p0.y;
            const double s1 = p1.x * p1.x + p1.y * p1.y;
            const double s2 = p2.x * p2.x + p2.y * p2.y;
            const Vec2d centre{(s0 * (p1.y - p2.y) + s1 * (p2.y - p0.y) + s2 * (p0.y - p1.y)) / d,
                               (s0 * (p2.x - p1.x) + s1 * (p0.x - p2.x) + s2 * (p1.x - p0.x)) / d};
            const double radius = (p0 - centre).length();
            double a0 = std::atan2(p0.y - centre.y, p0.x - centre.x);
            double a1 = std::atan2(p1.y - centre.y, p1.x - centre.x);
            double a2 = std::atan2(p2.y - centre.y, p2.x - centre.x);
            // Walk from p0 to p2 the way that passes through p1.
            const auto norm = [](double a) {
                while (a < 0.0)
                    a += 2.0 * M_PI;
                while (a >= 2.0 * M_PI)
                    a -= 2.0 * M_PI;
                return a;
            };
            double sweep = norm(a2 - a0);
            const double through = norm(a1 - a0);
            if (through > sweep)
                sweep = sweep - 2.0 * M_PI; // the other way round
            std::vector<Vec2d> pts;
            pts.reserve(kArcSegments + 1);
            for (int i = 0; i <= kArcSegments; ++i) {
                const double ang = a0 + sweep * double(i) / double(kArcSegments);
                pts.push_back(Vec2d{centre.x + radius * std::cos(ang),
                                    centre.y + radius * std::sin(ang)});
            }
            addPolyline(block, pts, false, g.width, g.layer, "arc", g.layerName, res);
            break;
        }
        case KicadGraphicKind::Circle: {
            if (g.pts.size() != 2)
                continue;
            const Vec2d& centre = g.pts[0];
            const double radius = (g.pts[1] - centre).length();
            if (radius <= 0.0)
                continue;
            std::vector<Vec2d> pts;
            pts.reserve(kCircleSegments + 1);
            for (int i = 0; i <= kCircleSegments; ++i) {
                const double ang = 2.0 * M_PI * double(i) / double(kCircleSegments);
                pts.push_back(Vec2d{centre.x + radius * std::cos(ang),
                                    centre.y + radius * std::sin(ang)});
            }
            addPolyline(block, pts, false, g.width, g.layer, "arc", g.layerName, res);
            break;
        }
        case KicadGraphicKind::Rect: {
            if (g.pts.size() != 2)
                continue;
            const Vec2d& a = g.pts[0];
            const Vec2d& b = g.pts[1];
            const std::vector<Vec2d> ring = {Vec2d{a.x, a.y}, Vec2d{b.x, a.y}, Vec2d{b.x, b.y},
                                             Vec2d{a.x, b.y}};
            addPolyline(block, ring, true, g.width, g.layer, g.filled ? "fill" : "track",
                        g.layerName, res);
            break;
        }
        case KicadGraphicKind::Poly: {
            addPolyline(block, g.pts, true, g.width, g.layer, g.filled ? "region" : "track",
                        g.layerName, res);
            break;
        }
        }
        if (g.layer == 0)
            ++noLayerCode;
    }
    if (noLayerCode > 0) {
        res.notes << QStringLiteral("%1 graphic(s) sit on a KiCad layer the document has no code "
                                    "for: carried with layer 0 and their KiCad name, never guessed "
                                    "onto a mechanical layer").arg(noLayerCode);
    }

    // ----------------------------------------------------------------- texts
    for (const KicadModText& t : fp.texts) {
        if (t.text.trimmed().isEmpty() || t.height <= 0.0)
            continue;
        auto text = std::make_unique<TextEntity>(t.position, t.height,
                                                 t.rotationDeg * kDegToRad, t.text);
        tagLayerAndRole(*text, t.layer, "text");
        tagKicadLayer(*text, t.layerName);
        text->setExtraValue(QStringLiteral("pcb.kicad_text"), t.kind);
        if (t.hidden)
            text->setExtraValue(QStringLiteral("pcb.kicad_hidden"), 1);
        block.entities.push_back(std::move(text));
        ++res.texts;
        if (std::abs(t.width - t.height) > 1e-6) {
            res.notes << QStringLiteral("text '%1' states a %2 x %3 mm font: the document's text "
                                        "entity states one height, so the width is not carried")
                             .arg(t.text)
                             .arg(t.height, 0, 'f', 3)
                             .arg(t.width, 0, 'f', 3);
        }
    }

    // ------------------------------------------------------------- metadata
    // The bag pcb/FootprintLib.h reads (kBlockMetaKey). Height and courtyard are
    // the format's own answers — KiCad is the one format that STATES a courtyard
    // (on F.CrtYd/B.CrtYd) — and a footprint that states none gets 0, never a
    // plausible-looking number.
    QJsonObject meta;
    meta[QStringLiteral("name")] = name;
    meta[QStringLiteral("height_mm")] = fp.heightMm;
    meta[QStringLiteral("description")] = fp.descr.isEmpty() ? fp.tags : fp.descr;
    meta[QStringLiteral("reference_layer")] = fp.referenceLayer();
    Vec2d lo, hi;
    if (fp.courtyard(lo, hi)) {
        // The MIN corner too (card LIB-6): a footprint control has to know
        // WHERE the rectangle is, and an imported courtyard is often not
        // centred on the anchor (a KiCad pin header's origin sits on pad 1).
        meta[QStringLiteral("courtyard")] = QJsonObject{
            {QStringLiteral("x"), lo.x},
            {QStringLiteral("y"), lo.y},
            {QStringLiteral("w"), hi.x - lo.x},
            {QStringLiteral("h"), hi.y - lo.y},
            // KiCad is the one format that STATES its courtyard (card LIB-10):
            // the layer IS the statement, so the bag names it. This reader folds
            // F.CrtYd and B.CrtYd onto one code, so the name follows the
            // footprint's copper side rather than guessing which one was drawn.
            {QStringLiteral("layer"), fp.referenceLayer() == 32 ? QStringLiteral("B.CrtYd")
                                                                : QStringLiteral("F.CrtYd")},
        };
    }
    block.meta[QString::fromLatin1(pcb::kBlockMetaKey)] = meta;

    if (fp.heightMm <= 0.0) {
        res.notes << QStringLiteral("the file states no height (the format has no height field, "
                                    "and no Height property is present): the block states 0");
    }
    // THE 3D REFERENCE (card LIB-5). KiCad states a PATH plus a placement —
    // never geometry — and its path is usually relative to a KiCad variable
    // (`${KICAD9_3DMODEL_DIR}`), which is carried VERBATIM: resolving a variable
    // this build does not have would point at a file that is not the model.
    if (!fp.models.empty()) {
        const KicadModModel& m = fp.models.front();
        pcb::FootprintModelRef ref;
        ref.path = m.path;
        ref.scaleX = m.scaleX;
        ref.scaleY = m.scaleY;
        ref.scaleZ = m.scaleZ;
        ref.offsetX = m.offsetX;
        ref.offsetY = m.offsetY;
        ref.offsetZ = m.offsetZ;
        ref.rotateX = m.rotateX;
        ref.rotateY = m.rotateY;
        ref.rotateZ = m.rotateZ;
        ref.source = QStringLiteral("kicad_mod");
        meta[QStringLiteral("model")] = pcb::footprintModelMeta(ref);
        block.meta[QString::fromLatin1(pcb::kBlockMetaKey)] = meta;
        res.notes << QStringLiteral("3D model stated by the file as a REFERENCE (path + "
                                    "placement, never geometry), carried in the block's "
                                    "metadata: %1")
                         .arg(m.path);
        if (fp.models.size() > 1) {
            QStringList rest;
            for (size_t k = 1; k < fp.models.size(); ++k)
                rest << fp.models[k].path;
            res.notes << QStringLiteral("%1 3D models are stated; the native reference carries "
                                        "the first one and names the rest: %2")
                             .arg(fp.models.size())
                             .arg(rest.join(QLatin1Char(' ')));
        }
    }
    if (block.entities.empty()) {
        res.error = QStringLiteral("footprint '%1' states nothing a block could carry: no pad, no "
                                   "drawing, no text").arg(name);
        return res;
    }
    res.ok = true;
    return res;
}

} // namespace viki
