#include "pcb/Route.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "geom/GeomUtil.h"
#include "pcb/Constraints.h"
#include "pcb/Drc.h"
#include "pcb/LayerTable.h"

namespace viki {
namespace pcb {
namespace {

constexpr double kTol = 1e-6;    // mm
constexpr double kDrcEps = 1e-6; // the DRC's own tolerance (pcb/Drc.cpp)

// The Altium Width rule spells it PREFEREDWIDTH (one R), the American spelling
// is accepted too: the file is the truth, the reader should not depend on which
// spelling a given Altium version writes.
const char* const kPreferredSpellings[] = {"PREFEREDWIDTH", "PREFERREDWIDTH"};

// Width parameters are NOT spelled the same on every layer: the reference boards
// write PREFEREDWIDTH for the outer layers (Altium's own spelling, one R) and a
// MIDLAYERn_PREFWIDTH / _MINWIDTH / _MAXWIDTH table for the inner ones (n =
// layer - 1). Reading MINLIMIT on an inner layer would silently answer with the
// OUTER bound, so each quantity is looked up per layer, most specific first.
struct WidthBounds {
    double preferred = -1.0;
    QString preferredParam;
    double min = -1.0;
    QString minParam;
    double max = -1.0;
    QString maxParam;
};

double innerLayerValue(const DesignRule& rule, int layer, const char* const suffix,
                       QString* param)
{
    if (layer < 2 || layer > 31)
        return -1.0;
    const QString key = QStringLiteral("MIDLAYER%1_%2").arg(layer - 1).arg(QLatin1String(suffix));
    const double v = rule.mm(key, -1.0);
    if (v > 0.0) {
        if (param)
            *param = key;
        return v;
    }
    return -1.0;
}

WidthBounds widthBounds(const DesignRule& rule, int layer)
{
    WidthBounds b;
    b.preferred = innerLayerValue(rule, layer, "PREFWIDTH", &b.preferredParam);
    if (b.preferred <= 0.0) {
        for (const char* const spelling : kPreferredSpellings) {
            const double v = rule.mm(QLatin1String(spelling), -1.0);
            if (v > 0.0) {
                b.preferred = v;
                b.preferredParam = QLatin1String(spelling);
                break;
            }
        }
    }
    b.min = innerLayerValue(rule, layer, "MINWIDTH", &b.minParam);
    if (b.min <= 0.0) {
        b.min = rule.mm(QStringLiteral("MINLIMIT"), -1.0);
        if (b.min > 0.0)
            b.minParam = QStringLiteral("MINLIMIT");
    }
    b.max = innerLayerValue(rule, layer, "MAXWIDTH", &b.maxParam);
    if (b.max <= 0.0) {
        b.max = rule.mm(QStringLiteral("MAXLIMIT"), -1.0);
        if (b.max > 0.0)
            b.maxParam = QStringLiteral("MAXLIMIT");
    }
    return b;
}

// The DesignRule behind a RuleResolution: the winner is named by (set, rule), so
// the caller reads the parameter that decided it instead of re-resolving.
const DesignRule* winningRule(const RuleLibrary& rules, const RuleResolution& res)
{
    if (!res.found)
        return nullptr;
    if (!res.ruleSet.isEmpty()) {
        if (const RuleSet* set = rules.byName(res.ruleSet))
            return set->rules.byName(res.ruleName);
    }
    for (const RuleSet& set : rules.sets) {
        if (!set.applied)
            continue;
        if (const DesignRule* r = set.rules.byName(res.ruleName))
            return r;
    }
    return nullptr;
}

QString scopeSubjectText(const QString& net, int layer)
{
    return QStringLiteral("net %1 on layer %2 (%3)")
        .arg(net.isEmpty() ? QStringLiteral("(no net)") : net)
        .arg(layer)
        .arg(pcbLayerField(layer));
}

bool samePoint(const Vec2d& a, const Vec2d& b) { return (a - b).lengthSq() <= kTol * kTol; }

bool pointInPolygon(const std::vector<Vec2d>& poly, const Vec2d& p)
{
    if (poly.size() < 3)
        return false;
    bool inside = false;
    for (size_t i = 0, j = poly.size() - 1; i < poly.size(); j = i++) {
        const Vec2d& a = poly[i];
        const Vec2d& b = poly[j];
        if (((a.y > p.y) != (b.y > p.y))
            && (p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y + 1e-30) + a.x))
            inside = !inside;
    }
    return inside;
}

} // namespace

// ---------------------------------------------------------------- the style

RouteStyle resolveRouteStyle(const Document& doc, const NetClassSet& classes,
                             const RuleLibrary& rules, const QString& net, int layer)
{
    RouteStyle s;
    s.net = net;
    s.layer = layer;

    ScopeSubject subject;
    subject.net = net;
    subject.netClass = classes.resolveNet(net).className;
    subject.isTrack = true;
    subject.layer = layer;

    // ------------------------------------------------------------------ width
    const RuleResolution wid = rules.resolve(QStringLiteral("Width"), subject);
    const DesignRule* wrule = winningRule(rules, wid);
    if (wrule) {
        s.widthRule = wid.ruleName;
        s.widthRuleSet = wid.ruleSet;
        const WidthBounds bounds = widthBounds(*wrule, layer);
        s.minWidth = bounds.min;
        s.maxWidth = bounds.max;
        if (wid.conflict)
            s.warnings << QStringLiteral("the Width rule is AMBIGUOUS for %1: %2 are tied at "
                                         "priority %3 — the first one is applied and the tie is "
                                         "reported, not averaged")
                              .arg(scopeSubjectText(net, layer), wid.tied.join(QStringLiteral(", ")))
                              .arg(wid.priority);

        if (bounds.preferred > 0.0) {
            s.width = bounds.preferred;
            s.widthFound = true;
            s.widthParam = bounds.preferredParam;
        } else if (bounds.min > 0.0) {
            // No preferred width stated: the narrowest legal track is the only
            // width the rules actually name, and the report says so instead of
            // inventing a comfortable default.
            s.width = bounds.min;
            s.widthFound = true;
            s.widthParam = bounds.minParam;
        }
        if (s.widthFound) {
            s.widthDetail = QStringLiteral("rule '%1'%2 %3 = %4 mm")
                                .arg(s.widthRule,
                                     s.widthRuleSet.isEmpty()
                                         ? QString()
                                         : QStringLiteral(" [%1]").arg(s.widthRuleSet),
                                     s.widthParam)
                                .arg(s.width, 0, 'f', 4);
        }
    } else {
        s.warnings << QStringLiteral("no Width rule resolves for %1 — the model states no width "
                                     "for this subject (%2 candidate(s) were skipped for an "
                                     "unsupported scope)")
                          .arg(scopeSubjectText(net, layer))
                          .arg(wid.excluded.size());
    }

    // --------------------------------------------------------------- corner
    const RuleResolution cor = rules.resolve(QStringLiteral("RoutingCorners"), subject);
    if (const DesignRule* crule = winningRule(rules, cor)) {
        s.cornerStyle = crule->raw(QStringLiteral("CORNERSTYLE"));
        s.cornerRule = cor.ruleName;
        const QString st = s.cornerStyle.toLower();
        if (st.contains(QLatin1String("90")))
            s.cornerAngle = 90;
        else if (st.contains(QLatin1String("45")))
            s.cornerAngle = 45;
        s.cornerDetail = QStringLiteral("rule '%1' CORNERSTYLE = %2")
                             .arg(s.cornerRule, s.cornerStyle);
    } else {
        s.warnings << QStringLiteral("no RoutingCorners rule resolves — the angle mode defaults "
                                     "to 45° and the report says so");
    }

    // ------------------------------------------------------------------ via
    const RuleResolution via = rules.resolve(QStringLiteral("RoutingVias"), subject);
    if (const DesignRule* vrule = winningRule(rules, via)) {
        s.via.found = true;
        s.via.diameter = vrule->mm(QStringLiteral("WIDTH"), 0.0);
        s.via.hole = vrule->mm(QStringLiteral("HOLEWIDTH"), 0.0);
        s.via.style = vrule->raw(QStringLiteral("VIASTYLE"));
        s.via.rule = via.ruleName;
        s.via.ruleSet = via.ruleSet;
        s.via.detail = QStringLiteral("rule '%1'%2 WIDTH %3, HOLEWIDTH %4")
                           .arg(via.ruleName,
                                via.ruleSet.isEmpty() ? QString()
                                                      : QStringLiteral(" [%1]").arg(via.ruleSet),
                                vrule->raw(QStringLiteral("WIDTH")),
                                vrule->raw(QStringLiteral("HOLEWIDTH")));
        if (!(s.via.diameter > 0.0))
            s.via.warnings << QStringLiteral("the RoutingVias rule states no WIDTH — no via can "
                                             "be placed, the layer change is refused");
        // A via must be drillable: the board's HoleSize rule gives the range.
        const RuleResolution holes = rules.resolve(QStringLiteral("HoleSize"), subject);
        if (const DesignRule* hrule = winningRule(rules, holes)) {
            const double hmin = hrule->mm(QStringLiteral("MINLIMIT"), -1.0);
            const double hmax = hrule->mm(QStringLiteral("MAXLIMIT"), -1.0);
            if (s.via.hole > 0.0 && hmin > 0.0 && s.via.hole < hmin - kTol)
                s.via.warnings << QStringLiteral("the RoutingVias HOLEWIDTH (%1 mm) is below the "
                                                 "HoleSize MINLIMIT (%2 mm)")
                                      .arg(s.via.hole, 0, 'f', 4)
                                      .arg(hmin, 0, 'f', 4);
            if (s.via.hole > 0.0 && hmax > 0.0 && s.via.hole > hmax + kTol)
                s.via.warnings << QStringLiteral("the RoutingVias HOLEWIDTH (%1 mm) is above the "
                                                 "HoleSize MAXLIMIT (%2 mm)")
                                      .arg(s.via.hole, 0, 'f', 4)
                                      .arg(hmax, 0, 'f', 4);
        }
    } else {
        s.via.warnings << QStringLiteral("no RoutingVias rule resolves for %1 — there is no via "
                                         "size to ask for, so a layer change is refused")
                              .arg(scopeSubjectText(net, layer));
    }
    return s;
}

// ---------------------------------------------------------------- geometry

std::vector<Vec2d> elbow(const Vec2d& from, const Vec2d& to, int angle)
{
    std::vector<Vec2d> out;
    const Vec2d d = to - from;
    if (d.lengthSq() <= kTol * kTol)
        return out;
    const double adx = std::abs(d.x), ady = std::abs(d.y);
    if (adx > kTol && ady > kTol) {
        if (angle == 90) {
            // One axis-aligned corner: the horizontal run first, then the
            // vertical one.
            out.push_back(Vec2d{to.x, from.y});
        } else if (angle == 45) {
            // The diagonal run first (min(|dx|,|dy|) on both axes), then the
            // axis remainder — the elbow Altium draws in 45-degree mode.
            const double m = std::min(adx, ady);
            const Vec2d corner{from.x + std::copysign(m, d.x), from.y + std::copysign(m, d.y)};
            if (!samePoint(corner, to))
                out.push_back(corner);
        }
    }
    out.push_back(to);
    return out;
}

CopperPick copperAt(const Document& doc, const Vec2d& p, double tolerance)
{
    CopperPick best;
    double bestSize = std::numeric_limits<double>::max();
    double bestRank = 4.0; // pad < via < track
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        double rank = 4.0, size = 0.0;
        bool hit = false;
        if (const auto* c = dynamic_cast<const CircleEntity*>(e)) {
            if (role != QLatin1String("pad") && role != QLatin1String("via"))
                continue;
            const double d = (p - c->center()).length();
            hit = d <= c->radius() + tolerance;
            size = c->radius() * 2.0;
            rank = role == QLatin1String("pad") ? 0.0 : 1.0;
        } else if (const auto* poly = dynamic_cast<const PolylineEntity*>(e)) {
            const auto& vs = poly->vertices();
            if (vs.size() < 2)
                continue;
            std::vector<Vec2d> pts;
            pts.reserve(vs.size());
            BBox2d box;
            for (const PolyVertex& v : vs) {
                pts.push_back(v.pos);
                box.expand(v.pos);
            }
            const double half = poly->width() / 2.0;
            if (poly->isClosed() && role == QLatin1String("pad")) {
                hit = pointInPolygon(pts, p);
                if (!hit) {
                    // A point just outside the outline still picks the pad: the
                    // click tolerance is the user's, not the geometry's.
                    for (size_t i = 0; i < pts.size(); ++i)
                        hit = hit
                              || distanceToSegment(p, pts[i], pts[(i + 1) % pts.size()])
                                     <= tolerance;
                }
                rank = 0.0;
            } else if (role == QLatin1String("track") || role == QLatin1String("arc")) {
                for (size_t i = 0; i + 1 < pts.size() && !hit; ++i)
                    hit = distanceToSegment(p, pts[i], pts[i + 1]) <= half + tolerance;
                rank = 2.0;
            } else {
                continue;
            }
            size = std::max(box.width(), box.height());
        } else {
            continue;
        }
        if (!hit)
            continue;
        if (rank < bestRank || (rank == bestRank && size < bestSize)) {
            bestRank = rank;
            bestSize = size;
            best.found = true;
            best.id = id;
            best.role = role;
            best.net = x.value(QStringLiteral("pcb.net")).toString();
            best.layer = x.value(QStringLiteral("pcb.layer")).toInt(0);
            if (role == QLatin1String("pad")) {
                best.label = QStringLiteral("pad %1.%2")
                                 .arg(x.value(QStringLiteral("pcb.comp")).toString(),
                                      x.value(QStringLiteral("pcb.pad")).toString());
            } else {
                best.label = role;
            }
        }
    }
    return best;
}

// ---------------------------------------------------------------- writing

ViaPlacement placeVia(Document& doc, const Vec2d& p, const QString& net, int fromLayer,
                      int toLayer, const ViaStyle& style, const NetClassSet& classes,
                      const RuleLibrary& rules, const ClearanceMatrix& matrix, bool force)
{
    ViaPlacement out;
    if (!(style.diameter > 0.0)) {
        out.detail = QStringLiteral("the board states no via size (RoutingVias) — nothing placed");
        return out;
    }
    const int lo = std::min(fromLayer, toLayer);
    const int hi = std::max(fromLayer, toLayer);
    if (!isCopperLayer(lo) || !isCopperLayer(hi) || lo == hi) {
        out.detail = QStringLiteral("a via joins two different copper layers (got %1 and %2)")
                         .arg(fromLayer)
                         .arg(toLayer);
        return out;
    }
    // A via is copper on every layer it crosses, and its footprint is a CIRCLE.
    // `probeSegment` measures a capsule (a track of width w between two points),
    // so the barrel is probed as the capsule that IS its circle to within a
    // micron: a segment one micron long, at the via diameter. That is the same
    // chain (rule -> set priority -> matrix), the same distance, and it errs by
    // half a micron on the SAFE side.
    const double kMicro = 1e-3; // mm
    for (const int layer : {lo, hi}) {
        const ClearanceProbe probe =
            probeSegment(doc, p - Vec2d{kMicro / 2.0, 0.0}, p + Vec2d{kMicro / 2.0, 0.0},
                         style.diameter, net, layer, classes, rules, matrix);
        if (probe.measured && probe.margin < -kDrcEps && !force) {
            out.detail = QStringLiteral("refused: the barrel would leave %1 mm to net %2 (%3), "
                                        "%4 mm required on layer %5")
                             .arg(probe.distance, 0, 'f', 4)
                             .arg(probe.netB)
                             .arg(probe.pair)
                             .arg(probe.required, 0, 'f', 4)
                             .arg(layer);
            return out;
        }
    }
    auto circle = std::make_unique<CircleEntity>(p, style.diameter / 2.0);
    circle->setLayerId(ensureBoardLayer(doc, lo));
    circle->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("via"));
    circle->setExtraValue(QStringLiteral("pcb.layer"), lo);
    circle->setExtraValue(QStringLiteral("pcb.net"), net);
    circle->setExtraValue(QStringLiteral("pcb.via_layers"),
                          QStringLiteral("%1-%2").arg(lo).arg(hi));
    out.id = doc.addEntity(std::move(circle));
    out.accepted = true;
    out.diameter = style.diameter;
    out.hole = style.hole;
    out.detail = QStringLiteral("via %1 mm (drill %2 mm) joining layers %3-%4 at (%5, %6)")
                     .arg(style.diameter, 0, 'f', 4)
                     .arg(style.hole, 0, 'f', 4)
                     .arg(lo)
                     .arg(hi)
                     .arg(p.x, 0, 'f', 3)
                     .arg(p.y, 0, 'f', 3);
    return out;
}

SegmentPlacement placeSegment(Document& doc, const Vec2d& a, const Vec2d& b, double width,
                              const QString& net, int layer, bool force,
                              const NetClassSet& classes, const RuleLibrary& rules,
                              const ClearanceMatrix& matrix)
{
    SegmentPlacement out;
    if ((b - a).lengthSq() <= kTol * kTol) {
        out.detail = QStringLiteral("zero-length segment — nothing to lay");
        return out;
    }
    out.probe = probeSegment(doc, a, b, width, net, layer, classes, rules, matrix);
    if (out.probe.measured && out.probe.margin < -kDrcEps && !force) {
        out.detail = QStringLiteral("refused: %1 mm to net %2 (%3), %4 mm required by the rules")
                         .arg(out.probe.distance, 0, 'f', 4)
                         .arg(out.probe.netB)
                         .arg(out.probe.pair)
                         .arg(out.probe.required, 0, 'f', 4);
        return out;
    }
    std::vector<PolyVertex> verts{PolyVertex{a, 0.0}, PolyVertex{b, 0.0}};
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), false);
    poly->setWidth(width);
    poly->setLayerId(ensureBoardLayer(doc, layer));
    poly->setExtraValue(QStringLiteral("pcb.role"), QStringLiteral("track"));
    poly->setExtraValue(QStringLiteral("pcb.layer"), layer);
    poly->setExtraValue(QStringLiteral("pcb.net"), net);
    out.id = doc.addEntity(std::move(poly));
    out.accepted = true;
    return out;
}

// ---------------------------------------------------------------- the gesture

RouteReport traceRoute(Document& doc, const RouteRequest& req, const NetClassSet& classes,
                       const RuleLibrary& rules, const ClearanceMatrix& matrix)
{
    RouteReport rep;
    rep.net = req.net;
    rep.layer = req.layer;
    if (req.points.size() < 2) {
        rep.error = QStringLiteral("a route needs at least two points (got %1)")
                        .arg(req.points.size());
        return rep;
    }
    if (!doc.inTransaction()) {
        rep.error = QStringLiteral("no transaction is open: a route writes copper and must be "
                                   "wrapped in one (TransactionScope) so a single UNDO takes it "
                                   "back");
        return rep;
    }

    // The net: named, or adopted from the copper the route starts on.
    if (rep.net.isEmpty()) {
        const CopperPick pick = copperAt(doc, req.points.front().pos, 0.0);
        if (pick.found && !pick.net.isEmpty()) {
            rep.net = pick.net;
            rep.netOrigin = QStringLiteral("adopted from %1 (%2)").arg(pick.label, pick.net);
        } else {
            rep.error = QStringLiteral("no net: the route starts on nothing that carries one — "
                                       "name it with NET <name>");
            return rep;
        }
    } else {
        rep.netOrigin = QStringLiteral("named by the caller");
    }

    RouteStyle style = resolveRouteStyle(doc, classes, rules, rep.net, req.layer);
    rep.width = style.width;
    rep.widthParam = style.widthParam;
    rep.widthRule = style.widthRule;
    rep.widthRuleSet = style.widthRuleSet;
    rep.viaDiameter = style.via.diameter;
    rep.viaHole = style.via.hole;
    rep.viaRule = style.via.rule;
    rep.angle = req.angle == 45 || req.angle == 90 ? req.angle : style.cornerAngle;
    rep.angleOrigin = req.angle == 45 || req.angle == 90
                          ? QStringLiteral("chosen by the caller")
                          : (style.cornerDetail.isEmpty()
                                 ? QStringLiteral("45° by default (no RoutingCorners rule)")
                                 : QStringLiteral("%1 (the board's rule)").arg(style.cornerDetail));
    for (const QString& w : style.warnings)
        rep.messages << w;
    for (const QString& w : style.via.warnings)
        rep.messages << w;

    // An explicit width is an OVERRIDE, and an override is judged by the rule's
    // own range before a millimetre of copper is written.
    double width = style.width;
    if (req.width > 0.0) {
        width = req.width;
        rep.widthParam = QStringLiteral("WIDTH override");
        if (style.minWidth > 0.0 && width < style.minWidth - kDrcEps) {
            rep.messages << QStringLiteral("the requested width %1 mm is below the Width rule's "
                                           "MINLIMIT %2 mm")
                                .arg(width, 0, 'f', 4)
                                .arg(style.minWidth, 0, 'f', 4);
            if (!req.force) {
                rep.widthRefusals += 1;
                rep.error = QStringLiteral("width %1 mm is narrower than the rule allows (%2 mm) "
                                           "— PCBROUTE FORCE writes it and lets PCBDRC name it")
                                .arg(width, 0, 'f', 4)
                                .arg(style.minWidth, 0, 'f', 4);
                return rep;
            }
        }
        if (style.maxWidth > 0.0 && width > style.maxWidth + kDrcEps) {
            rep.messages << QStringLiteral("the requested width %1 mm is above the Width rule's "
                                           "MAXLIMIT %2 mm")
                                .arg(width, 0, 'f', 4)
                                .arg(style.maxWidth, 0, 'f', 4);
        }
    }
    if (!(width > 0.0)) {
        rep.error = QStringLiteral("the design model resolves no width for net %1 on layer %2 — "
                                   "give one explicitly with WIDTH <mm>")
                        .arg(rep.net)
                        .arg(req.layer);
        return rep;
    }
    rep.width = width;

    // Where the route starts and ends, in terms of the copper it lands on: a
    // route between two pads has to say that its two ends ARE those pads.
    const CopperPick first = copperAt(doc, req.points.front().pos, 0.0);
    rep.startsOnPad = first.found && first.role == QLatin1String("pad");
    if (first.found)
        rep.startsOn = QStringLiteral("%1 (%2)").arg(first.label, first.net);

    int layer = req.layer;
    Vec2d prev = req.points.front().pos;
    int prevLayer = req.points.front().layer > 0 ? req.points.front().layer : layer;
    layer = prevLayer;

    for (size_t i = 1; i < req.points.size(); ++i) {
        const RoutePoint& rp = req.points[i];
        const int targetLayer = rp.layer > 0 ? rp.layer : layer;
        if (targetLayer != layer) {
            // A layer change is a via at the point the route has reached, sized
            // by the board's RoutingVias rule.
            const ViaPlacement vp = placeVia(doc, prev, rep.net, layer, targetLayer, style.via,
                                             classes, rules, matrix, req.force);
            if (!vp.accepted) {
                rep.refused += 1;
                rep.messages << QStringLiteral("layer change %1 → %2 at (%3, %4) refused: %5")
                                    .arg(layer)
                                    .arg(targetLayer)
                                    .arg(prev.x, 0, 'f', 3)
                                    .arg(prev.y, 0, 'f', 3)
                                    .arg(vp.detail);
                // Without the barrel the two layers are not joined: the rest of
                // the route would be copper floating on the far side. Stop here
                // rather than lay it.
                break;
            }
            rep.vias += 1;
            rep.viasCreated.push_back(vp.id);
            rep.messages << vp.detail;
            layer = targetLayer;
            rep.layer = layer;
        }

        const std::vector<Vec2d> pts = elbow(prev, rp.pos, rep.angle);
        if (pts.size() > 1)
            rep.corners += int(pts.size()) - 1;
        Vec2d from = prev;
        for (const Vec2d& to : pts) {
            const SegmentPlacement sp = placeSegment(doc, from, to, width, rep.net, layer,
                                                      req.force, classes, rules, matrix);
            if (!sp.accepted) {
                rep.refused += 1;
                rep.messages << QStringLiteral("segment (%1, %2) → (%3, %4) refused: %5")
                                    .arg(from.x, 0, 'f', 3)
                                    .arg(from.y, 0, 'f', 3)
                                    .arg(to.x, 0, 'f', 3)
                                    .arg(to.y, 0, 'f', 3)
                                    .arg(sp.detail);
                break;
            }
            rep.segments += 1;
            rep.created.push_back(sp.id);
            rep.length += (to - from).length();
            if (sp.probe.measured) {
                if (rep.segments == 1 || sp.probe.margin < rep.worstMargin) {
                    rep.worstMargin = sp.probe.margin;
                    rep.worstMarginNet = sp.probe.netB;
                }
                if (sp.probe.margin < -kDrcEps) {
                    rep.forced += 1;
                    rep.messages << QStringLiteral("segment (%1, %2) → (%3, %4) FORCED: %5 mm to "
                                                   "net %6, %7 mm required — PCBDRC will name it")
                                        .arg(from.x, 0, 'f', 3)
                                        .arg(from.y, 0, 'f', 3)
                                        .arg(to.x, 0, 'f', 3)
                                        .arg(to.y, 0, 'f', 3)
                                        .arg(sp.probe.distance, 0, 'f', 4)
                                        .arg(sp.probe.netB)
                                        .arg(sp.probe.required, 0, 'f', 4);
                }
            }
            from = to;
        }
        prev = rp.pos;
        prevLayer = layer;
    }

    const CopperPick last = copperAt(doc, req.points.back().pos, 0.0);
    rep.endsOnPad = last.found && last.role == QLatin1String("pad");
    if (last.found)
        rep.endsOn = QStringLiteral("%1 (%2)").arg(last.label, last.net);
    rep.hops = int(req.points.size()) - 1;
    rep.ok = rep.segments > 0;
    if (!rep.ok && rep.error.isEmpty() && rep.refused > 0)
        rep.error = QStringLiteral("every segment was refused — nothing was written");
    return rep;
}

// ---------------------------------------------------------------- editing

DeleteReport deleteCopper(Document& doc, const std::vector<EntityId>& ids, const QString& net,
                          bool wholeNet)
{
    DeleteReport rep;
    rep.net = net;
    if (!doc.inTransaction()) {
        rep.warnings << QStringLiteral("no transaction is open: nothing was deleted");
        return rep;
    }
    std::vector<EntityId> scope = ids;
    if (wholeNet) {
        if (net.isEmpty()) {
            rep.warnings << QStringLiteral("NET delete needs a net name");
            return rep;
        }
        scope.clear();
        for (EntityId id : doc.drawOrder()) {
            const Entity* e = doc.entity(id);
            if (!e)
                continue;
            const QJsonObject& x = e->extra();
            const QString role = x.value(QStringLiteral("pcb.role")).toString();
            if (role != QLatin1String("track") && role != QLatin1String("arc")
                && role != QLatin1String("via"))
                continue;
            if (x.value(QStringLiteral("pcb.net")).toString() != net)
                continue;
            scope.push_back(id);
        }
    }
    rep.requested = int(scope.size());
    for (EntityId id : scope) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        if (e->extra().value(QStringLiteral("pcb.role")).toString() == QLatin1String("via"))
            rep.vias += 1;
        if (doc.removeEntity(id)) {
            rep.removed += 1;
            rep.ids.push_back(id);
        }
    }
    if (rep.removed == 0)
        rep.warnings << QStringLiteral("nothing matched — no copper was deleted");
    return rep;
}

MoveReport moveTrackEnd(Document& doc, EntityId track, const Vec2d& from, const Vec2d& to,
                        double tolerance, const QString& net, int layer)
{
    MoveReport rep;
    rep.from = from;
    rep.to = to;
    if (!doc.inTransaction()) {
        rep.error = QStringLiteral("no transaction is open: nothing was moved");
        return rep;
    }
    const auto* e = dynamic_cast<const PolylineEntity*>(doc.entity(track));
    if (!e || e->vertices().size() != 2) {
        rep.error = QStringLiteral("that id is not a straight track");
        return rep;
    }
    const double tol = tolerance > 0.0 ? tolerance : 1e-3;
    // The endpoint that is actually at `from` (a click may be a few pixels off).
    const bool atA = (e->vertices()[0].pos - from).length() <= tol;
    const bool atB = (e->vertices()[1].pos - from).length() <= tol;
    if (!atA && !atB) {
        rep.error = QStringLiteral("no endpoint of that track is at the given point");
        return rep;
    }
    const Vec2d anchor = atA ? e->vertices()[0].pos : e->vertices()[1].pos;

    // Drag every copper object of the SAME net and layer whose endpoint is at the
    // anchor: a route that bends there must bend with the move, or the copper
    // detaches from itself.
    rep.ids.push_back(track);
    for (EntityId id : doc.drawOrder()) {
        if (id == track)
            continue;
        const Entity* other = doc.entity(id);
        if (!other)
            continue;
        const QJsonObject& x = other->extra();
        if (x.value(QStringLiteral("pcb.role")).toString() != QLatin1String("track"))
            continue;
        if (x.value(QStringLiteral("pcb.net")).toString() != net)
            continue;
        if (x.value(QStringLiteral("pcb.layer")).toInt(0) != layer)
            continue;
        const auto* p = dynamic_cast<const PolylineEntity*>(other);
        if (!p || p->vertices().size() != 2)
            continue;
        if ((p->vertices()[0].pos - anchor).length() <= tol
            || (p->vertices()[1].pos - anchor).length() <= tol)
            rep.ids.push_back(id);
    }

    for (EntityId id : rep.ids) {
        auto* p = dynamic_cast<PolylineEntity*>(doc.beginModify(id));
        if (!p) {
            doc.endModify(id);
            continue;
        }
        std::vector<PolyVertex> verts = p->vertices();
        bool touched = false;
        for (PolyVertex& v : verts) {
            if ((v.pos - anchor).length() <= tol) {
                v.pos = to;
                touched = true;
            }
        }
        if (touched) {
            p->setVertices(verts);
            rep.moved += 1;
        }
        doc.endModify(id);
    }
    rep.dragged = int(rep.ids.size());
    rep.ok = rep.moved > 0;
    if (!rep.ok)
        rep.error = QStringLiteral("no vertex moved");
    return rep;
}

// ---------------------------------------------------------------- the report

QString routeToText(const RouteReport& r, const QString& source)
{
    QStringList out;
    out << QStringLiteral("Route of %1").arg(source);
    out << QStringLiteral("  net        %1 (%2)").arg(r.net, r.netOrigin);
    out << QStringLiteral("  layer      %1 (%2)").arg(r.layer).arg(pcbLayerField(r.layer));
    out << QStringLiteral("  width      %1 mm from %2%3")
               .arg(r.width, 0, 'f', 4)
               .arg(r.widthParam.isEmpty() ? QStringLiteral("the rules") : r.widthParam,
                    r.widthRule.isEmpty()
                        ? QString()
                        : QStringLiteral(" · rule '%1'%2")
                              .arg(r.widthRule,
                                   r.widthRuleSet.isEmpty()
                                       ? QString()
                                       : QStringLiteral(" [%1]").arg(r.widthRuleSet)));
    out << QStringLiteral("  angle      %1° (%2)").arg(r.angle).arg(r.angleOrigin);
    out << QStringLiteral("  written    %1 segment(s), %2 corner(s), %3 via(s); %4 mm of copper")
               .arg(r.segments)
               .arg(r.corners)
               .arg(r.vias)
               .arg(r.length, 0, 'f', 3);
    if (r.refused > 0)
        out << QStringLiteral("  refused    %1 segment(s) — the clearance probe spoke BEFORE "
                              "anything was written")
                   .arg(r.refused);
    if (r.forced > 0)
        out << QStringLiteral("  FORCED     %1 segment(s) written in spite of the probe")
                   .arg(r.forced);
    if (!r.viaRule.isEmpty())
        out << QStringLiteral("  via rule   '%1' · %2 mm diameter, %3 mm drill")
                   .arg(r.viaRule)
                   .arg(r.viaDiameter, 0, 'f', 4)
                   .arg(r.viaHole, 0, 'f', 4);
    out << QStringLiteral("  ends       start %1 · end %2")
               .arg(r.startsOn.isEmpty() ? QStringLiteral("(nothing)") : r.startsOn,
                    r.endsOn.isEmpty() ? QStringLiteral("(nothing)") : r.endsOn);
    if (!r.worstMarginNet.isEmpty())
        out << QStringLiteral("  closest    %1 mm to net %2")
                   .arg(r.worstMargin, 0, 'f', 4)
                   .arg(r.worstMarginNet);
    for (const QString& m : r.messages)
        out << QStringLiteral("  · %1").arg(m);
    if (!r.error.isEmpty())
        out << QStringLiteral("  error      %1").arg(r.error);
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
