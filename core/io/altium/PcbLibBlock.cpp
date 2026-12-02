#include "io/altium/PcbLibBlock.h"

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
#include "pcb/LayerTable.h"
#include "pcb/PadStack.h"

namespace viki {
namespace {

constexpr double kDegToRad = M_PI / 180.0;

void tagLayerAndRole(Entity& e, int layer, const char* role)
{
    // The tag the pour reads to put the entity on a board layer: an INT, not a
    // string (pcb/FootprintLib.cpp insertFootprint reads it with toInt()).
    e.setExtraValue(QStringLiteral("pcb.role"), QString::fromLatin1(role));
    e.setExtraValue(QStringLiteral("pcb.layer"), layer);
}

void addStroke(BlockDef& block, const std::vector<Vec2d>& pts, bool closed, double width,
               int layer, const char* role, PcbLibBlockResult& res)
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
    block.entities.push_back(std::move(poly));
    ++res.strokes;
}

} // namespace

PcbLibBlockResult buildPcbLibBlock(const PcbLibFootprint& fp, BlockDef& block)
{
    PcbLibBlockResult res;
    block.entities.clear();
    block.meta = QJsonObject();

    const QString name = fp.name.trimmed();
    if (name.isEmpty()) {
        res.error = QStringLiteral("the footprint states no name: a block cannot be named after it");
        return res;
    }
    block.name = name;
    block.basePoint = fp.anchor;
    res.basePoint = fp.anchor;

    // ------------------------------------------------------------------ pads
    int throughPads = 0;
    double largestHole = 0.0;
    for (const PcbLibPad& p : fp.pads) {
        const Vec2d size = p.topSize; // the DRAWN size: the library states no stack
        if (size.x <= 0.0 || size.y <= 0.0) {
            res.notes << QStringLiteral("pad '%1' states no drawn size: not carried")
                             .arg(p.designator);
            continue;
        }
        const pcb::PadShape shape = pcb::padShapeFromAltium(size, p.shape);
        const pcb::PadGeometry g = pcb::padGeometry(
            p.position, pcb::PadSize{size.x, size.y}, p.rotationDeg * kDegToRad, shape);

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
        e->setExtraValue(QStringLiteral("pcb.pad"), p.designator);
        tagLayerAndRole(*e, p.layer, "pad");
        // THE DRILL (card LIB-6). The document model draws the pad's outline and
        // has no hole of its own, so the drill rides beside it as `pcb.hole` (mm,
        // the numeric accessor FootprintLib::readBlockPads uses). Without it a
        // control cannot refuse a pad narrower than its own hole, and the writer
        // would export a through-hole pad as a surface one.
        if (p.holeSize > 0.0)
            e->setExtraValue(QLatin1String(pcb::kPadHoleKey), p.holeSize);
        // THE PLATED STATE (card LIB-9). Altium states a `plated` flag on every
        // pad; a bare mounting hole states 0, and the control must know it has
        // no annular ring to judge rather than measure one that was never drawn.
        // Written as "1"/"0" from the file's own vocabulary, on every pad — an
        // SMD pad really is flagged 0 in the measured archives, and copying it
        // is what keeps an export faithful.
        e->setExtraValue(QLatin1String(pcb::kPadPlatedKey),
                         p.plated ? QStringLiteral("1") : QStringLiteral("0"));
        block.entities.push_back(std::move(e));
        ++res.pads;
        if (p.holeSize > 0.0) {
            ++throughPads;
            largestHole = std::max(largestHole, p.holeSize);
        }
    }
    if (throughPads > 0)
        res.notes << QStringLiteral("%1 through-hole pad(s), largest hole %2 mm: carried as the pad "
                                    "tag '%3' (mm) — the drawn entity is still only the outline")
                         .arg(throughPads)
                         .arg(largestHole, 0, 'f', 3)
                         .arg(QLatin1String(pcb::kPadHoleKey));

    // -------------------------------------------------------------- contours
    for (const PcbLibTrack& t : fp.tracks)
        addStroke(block, {t.start, t.end}, false, t.width, t.layer, "track", res);

    for (const PcbLibArc& a : fp.arcs) {
        if (a.radius <= 0.0)
            continue;
        double sweep = (a.endDeg - a.startDeg) * kDegToRad;
        while (sweep <= 0.0)
            sweep += 2.0 * M_PI;
        // The reader's declared approximation, with its count: an arc becomes a
        // 16-segment polyline (io/PcbDocIo.cpp `addArc`), so a library arc and a
        // board arc are the same entity.
        constexpr int kSegments = 16;
        std::vector<Vec2d> pts;
        pts.reserve(kSegments + 1);
        for (int i = 0; i <= kSegments; ++i) {
            const double ang = a.startDeg * kDegToRad + sweep * double(i) / double(kSegments);
            pts.push_back(Vec2d{a.center.x + a.radius * std::cos(ang),
                                a.center.y + a.radius * std::sin(ang)});
        }
        addStroke(block, pts, false, a.width, a.layer, "arc", res);
    }

    for (const PcbLibFill& f : fp.fills) {
        const double c = std::cos(f.rotationDeg * kDegToRad);
        const double s = std::sin(f.rotationDeg * kDegToRad);
        const Vec2d mid{(f.corner1.x + f.corner2.x) / 2.0, (f.corner1.y + f.corner2.y) / 2.0};
        const double hx = std::abs(f.corner2.x - f.corner1.x) / 2.0;
        const double hy = std::abs(f.corner2.y - f.corner1.y) / 2.0;
        std::vector<Vec2d> pts;
        for (const Vec2d& k : {Vec2d{-hx, -hy}, Vec2d{hx, -hy}, Vec2d{hx, hy}, Vec2d{-hx, hy}})
            pts.push_back(Vec2d{mid.x + k.x * c - k.y * s, mid.y + k.x * s + k.y * c});
        addStroke(block, pts, true, 0.0, f.layer, "fill", res);
    }

    for (const PcbLibRegion& r : fp.regions) {
        addStroke(block, r.outline, true, 0.0, r.layer, "region", res);
        if (r.holes > 0)
            res.notes << QStringLiteral("a region on layer %1 states %2 hole(s): the ring is "
                                        "carried, the holes are not")
                             .arg(r.layer)
                             .arg(r.holes);
    }

    // ----------------------------------------------------------------- texts
    for (const PcbLibText& t : fp.texts) {
        if (t.text.trimmed().isEmpty() || t.height <= 0.0)
            continue;
        auto text = std::make_unique<TextEntity>(t.position, t.height, t.rotationDeg * kDegToRad,
                                                t.text);
        tagLayerAndRole(*text, t.layer, "text");
        block.entities.push_back(std::move(text));
        ++res.texts;
    }

    // ------------------------------------------------------------- metadata
    // The bag pcb/FootprintLib.h reads (kBlockMetaKey). Height, courtyard and the
    // copper side are the READER's derived answers; a footprint that states none
    // gets 0 and says so, never a plausible-looking number.
    QJsonObject meta;
    meta[QStringLiteral("name")] = name;
    meta[QStringLiteral("height_mm")] = fp.heightMm;
    meta[QStringLiteral("description")] = fp.description;
    meta[QStringLiteral("reference_layer")] = fp.referenceLayer();
    const PcbLibCourtyard court = fp.courtyardRect();
    if (court.found) {
        // The MIN corner too (card LIB-6): a footprint control has to know
        // WHERE the rectangle is, and an imported courtyard is often not
        // centred on the anchor (a KiCad pin header's origin sits on pad 1).
        // And WHERE IT WAS READ (card LIB-10): the format has no courtyard
        // field, so the layer is a vendor's convention — Altium's own libraries
        // draw it on Mechanical 15, UltraLibrarian on Mechanical 16. A reader
        // that does not name the layer hides that difference from every report
        // downstream, and `rejected_layer` says which one it did not use.
        QJsonObject rect{
            {QStringLiteral("x"), court.min.x},
            {QStringLiteral("y"), court.min.y},
            {QStringLiteral("w"), court.max.x - court.min.x},
            {QStringLiteral("h"), court.max.y - court.min.y},
            {QStringLiteral("layer"), pcb::pcbLayerField(court.layer)},
        };
        if (court.rejectedLayer > 0) {
            rect.insert(QStringLiteral("rejected_layer"),
                        pcb::pcbLayerField(court.rejectedLayer));
            res.notes << QStringLiteral("the courtyard is read on %1: the rectangle on %2 "
                                        "does not contain the pads")
                             .arg(pcb::pcbLayerField(court.layer),
                                  pcb::pcbLayerField(court.rejectedLayer));
        }
        meta[QStringLiteral("courtyard")] = rect;
    }
    // THE 3D REFERENCE (card LIB-5): a path plus a placement, exactly what the
    // record states. Altium keeps MODEL.2D.X/Y as the in-plane offset and DZ as
    // the vertical one, ROTX/ROTY/ROTZ as the model's rotation, and has no
    // scale at all — the native reference therefore states 1/1/1, not a guess.
    if (!fp.models.empty()) {
        const PcbLibModel& m = fp.models.front();
        pcb::FootprintModelRef ref;
        ref.path = m.name;
        ref.offsetX = m.offset2d.x;
        ref.offsetY = m.offset2d.y;
        ref.offsetZ = m.dz;
        ref.rotateX = m.rotX;
        ref.rotateY = m.rotY;
        ref.rotateZ = m.rotZ;
        ref.rotate2d = m.rotation2d;
        ref.modelType = m.modelType;
        ref.checksum = m.checksum;
        ref.source = QStringLiteral("pcblib");
        ref.id = m.id;
        ref.embedded = m.embedded;
        meta[QStringLiteral("model")] = pcb::footprintModelMeta(ref);
        if (fp.models.size() > 1)
            res.notes << QStringLiteral("%1 3D models are stated; the native reference carries "
                                        "the first one ('%2') and names the rest: %3")
                             .arg(fp.models.size())
                             .arg(m.name, [&fp] {
                                 QStringList rest;
                                 for (size_t k = 1; k < fp.models.size(); ++k)
                                     rest << fp.models[k].name;
                                 return rest.join(QLatin1Char(' '));
                             }());
    }
    block.meta[QString::fromLatin1(pcb::kBlockMetaKey)] = meta;

    if (!fp.models.empty()) {
        QStringList refs;
        for (const PcbLibModel& m : fp.models)
            refs << QStringLiteral("%1{%2}").arg(m.name, m.id);
        res.notes << QStringLiteral("3D body stated by the library as a REFERENCE (path + "
                                    "placement, never geometry), carried in the block's "
                                    "metadata: %1")
                         .arg(refs.join(QLatin1Char(' ')));
    }
    if (block.entities.empty()) {
        res.error = QStringLiteral("footprint '%1' states nothing a block could carry: no pad, no "
                                   "contour, no text").arg(name);
        return res;
    }
    res.ok = true;
    return res;
}

} // namespace viki
