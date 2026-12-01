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
#include "pcb/Polygon.h"

namespace viki {
namespace pcb {
namespace {

constexpr double kTol = 1e-6;    // mm
// The DRC's own tolerance, taken FROM the DRC (pcb/Drc.h): a guardrail stricter
// than the check it predicts refuses copper the check accepts.
constexpr double kDrcEps = kDrcToleranceMm;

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

// ------------------------------------------------------------- conflict modes

QString conflictModeName(ConflictMode mode)
{
    switch (mode) {
    case ConflictMode::Walkaround:
        return QStringLiteral("WALKAROUND");
    case ConflictMode::PushShove:
        return QStringLiteral("PUSHSHOVE");
    case ConflictMode::Cross:
        return QStringLiteral("CROSS");
    case ConflictMode::Ignore:
        return QStringLiteral("IGNORE");
    case ConflictMode::Stop:
        break;
    }
    return QStringLiteral("STOP");
}

bool parseConflictMode(const QString& text, ConflictMode& out)
{
    QString t = text.trimmed().toUpper();
    t.remove(QLatin1Char(' '));
    if (t.isEmpty())
        return false;
    if (t == QLatin1String("STOP") || t == QLatin1String("NONE") || t == QLatin1String("REFUSE")) {
        out = ConflictMode::Stop;
        return true;
    }
    if (t == QLatin1String("WALKAROUND") || t == QLatin1String("WALK")
        || t == QLatin1String("AROUND")) {
        out = ConflictMode::Walkaround;
        return true;
    }
    if (t == QLatin1String("PUSHSHOVE") || t == QLatin1String("PUSH")
        || t == QLatin1String("SHOVE") || t == QLatin1String("PUSH&SHOVE")
        || t == QLatin1String("PUSHANDSHOVE") || t == QLatin1String("PUSH+SHOVE")) {
        out = ConflictMode::PushShove;
        return true;
    }
    if (t == QLatin1String("IGNORE") || t == QLatin1String("IGNOREALL")) {
        out = ConflictMode::Ignore;
        return true;
    }
    // The words a hand reaches for when what it wants is to get ACROSS: the word
    // the practitioner used for the gesture ("croisement d'obstacle"), and the
    // two a router's vocabulary offers for it.
    if (t == QLatin1String("CROSS") || t == QLatin1String("ACROSS")
        || t == QLatin1String("THROUGH")) {
        out = ConflictMode::Cross;
        return true;
    }
    return false;
}

ConflictMode nextConflictMode(ConflictMode mode)
{
    switch (mode) {
    case ConflictMode::Stop:
        return ConflictMode::Walkaround;
    case ConflictMode::Walkaround:
        return ConflictMode::PushShove;
    case ConflictMode::PushShove:
        return ConflictMode::Cross;
    case ConflictMode::Cross:
        return ConflictMode::Ignore;
    case ConflictMode::Ignore:
        break;
    }
    return ConflictMode::Stop;
}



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
        // The rule's own declared range, read so an INSTANCE size (issue #16) can
        // be checked against what the board allows instead of against a constant.
        s.via.minWidth = vrule->mm(QStringLiteral("MINWIDTH"), 0.0);
        s.via.maxWidth = vrule->mm(QStringLiteral("MAXWIDTH"), 0.0);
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

// ------------------------------------------------- PCB-UX2: the node rule

namespace {

QString roleTag(const Entity& e)
{
    return e.extra().value(QStringLiteral("pcb.role")).toString();
}

QString netTag(const Entity& e)
{
    return e.extra().value(QStringLiteral("pcb.net")).toString();
}

int layerTag(const Entity& e)
{
    return e.extra().value(QStringLiteral("pcb.layer")).toInt(0);
}

const PolylineEntity* straightTrackOf(const Entity* e)
{
    if (!e || roleTag(*e) != QLatin1String("track"))
        return nullptr;
    const auto* p = dynamic_cast<const PolylineEntity*>(e);
    if (!p || p->vertices().size() != 2)
        return nullptr;
    return p;
}

// Does the copper of `e` pass within `tol` of `p`? A pad or a via is hit from its
// INTERIOR as well as its rim (a track may end in the middle of a pad, which is
// the ordinary way a route terminates), a stroked polyline from its centre-line
// plus half its width, and any other geometry from its handles.
bool copperReaches(const Entity& e, const Vec2d& p, double tol)
{
    if (const auto* c = dynamic_cast<const CircleEntity*>(&e))
        return (p - c->center()).length() <= c->radius() + tol;
    if (const auto* poly = dynamic_cast<const PolylineEntity*>(&e)) {
        const auto& vs = poly->vertices();
        if (vs.empty())
            return false;
        if (poly->isClosed() && roleTag(e) == QLatin1String("pad")) {
            std::vector<Vec2d> pts;
            pts.reserve(vs.size());
            for (const PolyVertex& v : vs)
                pts.push_back(v.pos);
            if (pointInPolygon(pts, p))
                return true;
        }
        const size_t n = vs.size();
        const size_t last = poly->isClosed() ? n : n - 1;
        for (size_t i = 0; i < last; ++i)
            if (distanceToSegment(p, vs[i].pos, vs[(i + 1) % n].pos) <= poly->width() / 2.0 + tol)
                return true;
        if (n == 1 && (vs[0].pos - p).length() <= tol)
            return true;
    }
    for (const Vec2d& g : e.gripPoints())
        if ((g - p).length() <= tol)
            return true;
    return false;
}

} // namespace

QString anchorObjectName(const Entity& e)
{
    const QString role = roleTag(e);
    QString label = role.isEmpty() ? QLatin1String(e.typeName()) : role;
    if (role == QLatin1String("pad")) {
        const QString comp = e.extra().value(QStringLiteral("pcb.comp")).toString();
        if (!comp.isEmpty()) {
            const QString pad = e.extra().value(QStringLiteral("pcb.pad")).toString();
            return QStringLiteral("pad %1.%2")
                .arg(comp, pad.isEmpty() ? QStringLiteral("?") : pad);
        }
    }
    return label;
}

TrackNode trackNodeAt(const Document& doc, const Vec2d& node, const QString& net, int layer,
                      double tolerance, EntityId except)
{
    TrackNode out;
    out.point = node;
    const double tol = tolerance > 0.0 ? tolerance : 1e-3;
    for (const EntityId id : doc.drawOrder()) {
        if (id == except)
            continue;
        const Entity* e = doc.entity(id);
        if (!e || netTag(*e) != net)
            continue;
        const QString role = roleTag(*e);
        // A pad and a via are TERMINALS: they are copper on every layer the board
        // uses, so the layer test does not apply to them.
        const bool terminal = role == QLatin1String("pad") || role == QLatin1String("via");
        if (!terminal && layerTag(*e) != layer)
            continue;
        if (const PolylineEntity* p = straightTrackOf(e)) {
            const auto& vs = p->vertices();
            if ((vs[0].pos - node).length() <= tol || (vs[1].pos - node).length() <= tol)
                out.followers.push_back(id); // a route that bends here bends with it
            else if (copperReaches(*e, node, tol))
                out.anchors.push_back(id); // a track crossing the node cannot bend away
            continue;
        }
        if (copperReaches(*e, node, tol))
            out.anchors.push_back(id);
    }
    return out;
}

// ---------------------------------------------------------------- writing

// A via is copper on every layer it crosses, and its footprint is a CIRCLE — so
// it is measured as a DISK (pcb/Drc.h `probeDisk`), not as the capsule a track
// is. Approximating it with a one-micron capsule used to refuse a barrel placed
// exactly at the clearance the rules ask, which is where a bundle's pitch puts
// it. ONE function, because ActiveRoute's MEASURE pass has to ask exactly the
// question this write pass will ask (PCB-M8v).
ClearanceProbe probeVia(const Document& doc, const Vec2d& p, double diameter, const QString& net,
                        int layer, const NetClassSet& classes, const RuleLibrary& rules,
                        const ClearanceMatrix& matrix)
{
    return probeDisk(doc, p, diameter, net, layer, classes, rules, matrix);
}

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
    // The barrel's copper exists on BOTH layers it joins, so both are measured —
    // with the same probe the DRC and the next route will apply.
    //
    // A POUR IS NOT A WALL FOR A BARREL EITHER (PCB-POURS-D). A barrel is copper
    // on every layer it crosses, so the fill it lands in stops at the clearance the
    // rules ask — exactly as it does under a new track (PCB-POURS-C). Every other
    // obstacle refuses the barrel by name, and nothing is written. The whole check
    // runs before the copper is placed, so a refusal still writes nothing.
    bool carve = false;
    for (const int layer : {lo, hi}) {
        const ClearanceProbe probe = probeVia(doc, p, style.diameter, net, layer, classes, rules,
                                              matrix);
        if (force || !(probe.measured && probe.margin < -kDrcEps))
            continue;
        for (const BlockingCopper& bc : blockingDisk(doc, p, style.diameter, net, layer, classes,
                                                     rules, matrix)) {
            if (bc.margin >= -kDrcEps)
                break; // sorted by margin: past the first one that fits, nothing blocks
            const bool pour =
                bc.role == QLatin1String("region") || bc.role == QLatin1String("region_hole");
            QString why;
            if (!pour || !pcb::pourCanBeCarved(doc, bc.id, &why)) {
                out.detail = QStringLiteral("refused: the barrel would leave %1 mm to net %2 (%3), "
                                            "%4 mm required on layer %5 — %6 is not a carveable "
                                            "pour, so the barrel cannot pass it%7")
                                 .arg(bc.distance, 0, 'f', 4)
                                 .arg(bc.net)
                                 .arg(bc.pair)
                                 .arg(bc.required, 0, 'f', 4)
                                 .arg(layer)
                                 .arg(bc.label)
                                 .arg(pour ? QStringLiteral(" (%1)").arg(why) : QString());
                return out;
            }
        }
        carve = true;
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
    if (!carve)
        return out;
    // The carve, then the guardrail ARMED AGAIN on the board it leaves: the fill no
    // longer hides a violation on either layer, and nothing else may be violated.
    pcb::ZoneRules zr;
    zr.classes = classes;
    zr.rules = rules;
    zr.matrix = matrix;
    const pcb::CarveReport carved = pcb::carvePoursAround(doc, zr, out.id);
    QString why = carved.error;
    if (carved.ok) {
        bool stillBlocked = false;
        for (const int layer : {lo, hi}) {
            const ClearanceProbe after = probeVia(doc, p, style.diameter, net, layer, classes,
                                                  rules, matrix);
            if (after.measured && after.margin < -kDrcEps) {
                stillBlocked = true;
                why = QStringLiteral("refused: after the carve the barrel would still leave %1 mm "
                                     "to net %2 (%3), %4 mm required on layer %5 — %6 is still in "
                                     "the way")
                          .arg(after.distance, 0, 'f', 4)
                          .arg(after.netB)
                          .arg(after.pair)
                          .arg(after.required, 0, 'f', 4)
                          .arg(layer)
                          .arg(after.labelB);
                break;
            }
        }
        if (!stillBlocked) {
            if (!carved.messages.isEmpty())
                out.detail += QStringLiteral(" · %1").arg(carved.messages.join(QStringLiteral(" · ")));
            out.carved = true;
            out.carvedArea = carved.removed;
            return out;
        }
        if (!carved.messages.isEmpty())
            why += QStringLiteral(" (%1)").arg(carved.messages.join(QStringLiteral(" · ")));
    }
    // The barrel does not survive: take it back AND put the pour back exactly as it
    // was. A refused barrel writes NOTHING, carves included.
    doc.removeEntity(out.id);
    pcb::restoreCarves(doc, carved);
    out.id = kInvalidEntityId;
    out.accepted = false;
    out.diameter = 0.0;
    out.hole = 0.0;
    out.detail = why;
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
    // A POUR IS NOT A WALL (PCB-POURS-C). Every other object in the way refuses the
    // candidate before anything is written — same numbers as before. A pour is the
    // one obstacle a route may CROSS, because its copper can be carved away around
    // the new track: the fill the file states minus the clearance the rules ask for,
    // which is the copper a re-pour would leave at that spot. The whole check runs
    // first, so a refusal still writes NOTHING (no entity, no carve).
    bool carve = false;
    if (out.probe.measured && out.probe.margin < -kDrcEps && !force) {
        if (out.probe.roleB != QLatin1String("region")
            && out.probe.roleB != QLatin1String("region_hole")) {
            out.detail = QStringLiteral("%1 mm to net %2 (%3), %4 mm required by the rules")
                             .arg(out.probe.distance, 0, 'f', 4)
                             .arg(out.probe.netB)
                             .arg(out.probe.pair)
                             .arg(out.probe.required, 0, 'f', 4);
            return out;
        }
        for (const BlockingCopper& bc :
             blockingCopper(doc, a, b, width, net, layer, classes, rules, matrix)) {
            if (bc.margin >= -kDrcEps)
                break; // sorted by margin: past the first one that fits, nothing blocks
            const bool pour = bc.role == QLatin1String("region")
                              || bc.role == QLatin1String("region_hole");
            if (!pour) {
                out.detail = QStringLiteral("%1 mm to net %2 (%3), %4 mm required by the rules — "
                                            "and %5 is not a pour, so the route cannot pass it")
                                 .arg(bc.distance, 0, 'f', 4)
                                 .arg(bc.net)
                                 .arg(bc.pair)
                                 .arg(bc.required, 0, 'f', 4)
                                 .arg(bc.label);
                return out;
            }
            QString why;
            if (!pcb::pourCanBeCarved(doc, bc.id, &why)) {
                out.detail = QStringLiteral("%1 mm to net %2 (%3), %4 mm required by the rules — "
                                            "%5 cannot be carved: %6")
                                 .arg(bc.distance, 0, 'f', 4)
                                 .arg(bc.net)
                                 .arg(bc.pair)
                                 .arg(bc.required, 0, 'f', 4)
                                 .arg(bc.label, why);
                return out;
            }
        }
        carve = true;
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
    if (carve) {
        pcb::ZoneRules zr;
        zr.classes = classes;
        zr.rules = rules;
        zr.matrix = matrix;
        const pcb::CarveReport carved = pcb::carvePoursAround(doc, zr, out.id);
        QString why = carved.error;
        if (carved.ok) {
            // The guardrail is ARMED AGAIN on the board as the carve leaves it: the
            // pour no longer hides a violation, and nothing else may be violated.
            const ClearanceProbe after = probeSegment(doc, a, b, width, net, layer, classes,
                                                      rules, matrix);
            if (!(after.measured && after.margin < -kDrcEps)) {
                out.carved = true;
                out.carvedArea = carved.removed;
                out.detail = carved.messages.join(QStringLiteral(" · "));
                // The candidate AS ASKED was blocked by the fill; what the board now
                // holds is the copper the carve left, measured again. Reporting the
                // as-asked margin is what printed « closest -0.1016 mm » for copper
                // that sits exactly at the clearance the rules ask (PCB-RT1b).
                out.probe = after;
                return out;
            }
            why = QStringLiteral("%1 mm to net %2 (%3) after the carve, %4 mm required by the "
                                 "rules — %5 is still in the way")
                      .arg(after.distance, 0, 'f', 4)
                      .arg(after.netB)
                      .arg(after.pair)
                      .arg(after.required, 0, 'f', 4)
                      .arg(after.labelB);
            if (!carved.messages.isEmpty())
                why += QStringLiteral(" (%1)").arg(carved.messages.join(QStringLiteral(" · ")));
        }
        // The candidate does not survive: take the copper back AND put the pour back
        // exactly as it was. A refused candidate writes NOTHING, carves included.
        doc.removeEntity(out.id);
        pcb::restoreCarves(doc, carved);
        out.id = kInvalidEntityId;
        out.accepted = false;
        out.carved = false;
        out.detail = why;
        return out;
    }
    return out;
}

// ------------------------------------------------- the conflict negotiation
namespace {

// How much extra distance a shove or a detour adds beyond the rule's own
// requirement. A tenth of a micron: enough to keep a measurement ON the
// boundary from reading as a violation, small enough that the reported
// displacement is the rule's number and not a fudge factor.
constexpr double kConflictSafety = 1e-4; // mm

// The router's own crossing test: two straight runs that INTERSECT. Used to
// refuse a push-and-shove that could never work by displacing the obstacle —
// naming that instead of drawing a 25 mm absurdity.
bool segmentsCross(const Vec2d& a, const Vec2d& b, const Vec2d& c, const Vec2d& d)
{
    const auto cross = [](const Vec2d& o, const Vec2d& p, const Vec2d& q) {
        return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x);
    };
    const double d1 = cross(c, d, a), d2 = cross(c, d, b);
    const double d3 = cross(a, b, c), d4 = cross(a, b, d);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

// One straight track as a displacement sees it. Anything that is not a
// two-vertex open polyline cannot be pushed, and says why in `reason`.
struct TrackBox {
    bool ok = false;
    EntityId id = kInvalidEntityId;
    Vec2d a, b;
    double width = 0.0;
    QString reason;
};

TrackBox trackBox(const Document& doc, EntityId id)
{
    TrackBox t;
    t.id = id;
    const Entity* e = doc.entity(id);
    if (!e) {
        t.reason = QStringLiteral("the object is no longer in the document");
        return t;
    }
    const auto* p = dynamic_cast<const PolylineEntity*>(e);
    if (!p || p->isClosed() || p->vertices().size() != 2) {
        t.reason = QStringLiteral("it is not a straight two-vertex track");
        return t;
    }
    t.a = p->vertices()[0].pos;
    t.b = p->vertices()[1].pos;
    t.width = p->width();
    if ((t.b - t.a).lengthSq() <= 1e-12) {
        t.reason = QStringLiteral("it has no length");
        return t;
    }
    t.ok = true;
    return t;
}

bool writeVertices(Document& doc, EntityId id, const std::vector<PolyVertex>& v)
{
    auto* p = dynamic_cast<PolylineEntity*>(doc.beginModify(id));
    if (!p) {
        doc.endModify(id);
        return false;
    }
    p->setVertices(v);
    doc.endModify(id);
    return true;
}

std::vector<PolyVertex> polylineOf(const std::vector<Vec2d>& pts)
{
    std::vector<PolyVertex> out;
    out.reserve(pts.size());
    for (const Vec2d& p : pts)
        out.push_back(PolyVertex{p, 0.0});
    return out;
}

// PCB-RT1b — A POUR IS NOT A WALL FOR THE NEGOTIATION EITHER. `placeSegment` and
// `placeVia` already carve a carveable pour and then RE-MEASURE the copper on the
// board the carve leaves (PCB-POURS-C/-D). The negotiation above them must ask the
// same question the write will ask: the fill is not an object to go around, to push
// or to change layer for, and only what would still be violated AFTER the carve can
// refuse a candidate or bend its geometry.
//
// Measured 2026-12-01 on S5M0PCBA1 (card t_7dc7febb): with the GND fill in the
// blocking set, CROSS reported a 15.9037 mm lateral envelope on a hop whose real
// obstruction is one 0.2 mm track, and « the two barrels would not fit inside a
// 7.6750 mm hop » on a hop the pour-free board crosses with two barrels 1.404 mm
// apart. The same document, same points, same request: the fill was the whole
// difference.
bool isCarveablePour(const Document& doc, const BlockingCopper& bc)
{
    if (bc.role != QLatin1String("region") && bc.role != QLatin1String("region_hole"))
        return false;
    QString why;
    return pcb::pourCanBeCarved(doc, bc.id, &why);
}

// A candidate measured for a NEGOTIATION: the probe as asked, plus the first
// blocker that would SURVIVE the carve — the one object the negotiation has to deal
// with. `blocked` is false when nothing but carveable fill is in the way, and then
// the write path (placeSegment/placeVia) carves and re-measures. Keeping the blocker
// itself lets each call site keep the words it already printed.
struct NegotiationProbe {
    ClearanceProbe probe;
    bool blocked = false;
    BlockingCopper blocker;
};

NegotiationProbe measureForNegotiation(const Document& doc, const ClearanceProbe& probe,
                                       std::vector<BlockingCopper>&& blockers)
{
    NegotiationProbe np;
    np.probe = probe;
    if (!(probe.measured && probe.margin < -kDrcEps))
        return np;
    for (const BlockingCopper& bc : blockers) {
        if (bc.margin >= -kDrcEps)
            break; // sorted by margin: past the first one that fits, nothing blocks
        if (isCarveablePour(doc, bc))
            continue;
        np.blocked = true;
        np.blocker = bc;
        break;
    }
    return np;
}

// A tracked candidate: measured as the capsule it is.
NegotiationProbe segmentForNegotiation(const Document& doc, const Vec2d& a, const Vec2d& b,
                                       double width, const QString& net, int layer,
                                       const NetClassSet& classes, const RuleLibrary& rules,
                                       const ClearanceMatrix& matrix)
{
    return measureForNegotiation(
        doc, probeSegment(doc, a, b, width, net, layer, classes, rules, matrix),
        blockingCopper(doc, a, b, width, net, layer, classes, rules, matrix));
}

// A BARREL: measured as the DISK it is (pcb/Drc.h `probeDisk`), the same question
// `placeVia` asks — a capsule approximation would refuse a via placed exactly at
// the clearance the rules ask, which is where a crossing puts it.
NegotiationProbe diskForNegotiation(const Document& doc, const Vec2d& p, double diameter,
                                    const QString& net, int layer, const NetClassSet& classes,
                                    const RuleLibrary& rules, const ClearanceMatrix& matrix)
{
    return measureForNegotiation(
        doc, probeDisk(doc, p, diameter, net, layer, classes, rules, matrix),
        blockingDisk(doc, p, diameter, net, layer, classes, rules, matrix));
}

// Measures a PLANNED geometry (a future obstacle position, or a detour) against
// the board as it stands, with the same probe the written copper will face.
// Same-net copper is skipped by the probe, so an obstacle cannot make its own
// future position fail. A carveable pour does not make it fail either: the write
// carves it. `why` carries the numbers of the first piece that does not clear.
bool plannedGeometryClears(const Document& doc, const std::vector<Vec2d>& pts, double width,
                           const QString& net, int layer, const NetClassSet& classes,
                           const RuleLibrary& rules, const ClearanceMatrix& matrix, QString& why)
{
    for (size_t i = 0; i + 1 < pts.size(); ++i) {
        if ((pts[i + 1] - pts[i]).lengthSq() <= kTol * kTol)
            continue;
        const NegotiationProbe np =
            segmentForNegotiation(doc, pts[i], pts[i + 1], width, net, layer, classes, rules,
                                  matrix);
        if (np.blocked) {
            why = QStringLiteral("leave %1 mm to net %2 (%3) where %4 mm are required")
                      .arg(np.blocker.distance, 0, 'f', 4)
                      .arg(np.blocker.net)
                      .arg(np.blocker.pair)
                      .arg(np.blocker.required, 0, 'f', 4);
            return false;
        }
    }
    return true;
}

} // namespace

// The measurement of a candidate that a negotiation must beat.
static bool blockedBy(const ClearanceProbe& p) { return p.measured && p.margin < -kDrcEps; }

LaidSegment placeSegmentInMode(Document& doc, const Vec2d& a, const Vec2d& b, double width,
                               const QString& net, int layer, ConflictMode mode, bool force,
                               const NetClassSet& classes, const RuleLibrary& rules,
                               const ClearanceMatrix& matrix)
{
    LaidSegment out;
    out.probe = probeSegment(doc, a, b, width, net, layer, classes, rules, matrix);
    out.marginMeasured = out.probe.measured;
    out.margin = out.probe.margin;

    const auto writePlain = [&](bool forced) {
        const SegmentPlacement sp =
            placeSegment(doc, a, b, width, net, layer, forced, classes, rules, matrix);
        out.detail = sp.detail;
        if (sp.accepted) {
            out.accepted = true;
            out.ids.push_back(sp.id);
            out.length = (b - a).length();
            out.ignored = forced && blockedBy(sp.probe);
            // PCB-POURS-D — the carve a pour cost is carried back, so the gesture
            // can say what it took out of the board instead of only that it passed.
            out.carved = sp.carved;
            out.carvedArea = sp.carvedArea;
            if (sp.carved && sp.probe.measured) {
                // The margin a report publishes is the one the WRITTEN copper has,
                // not the one the fill gave the candidate before the carve (PCB-RT1b).
                out.marginMeasured = true;
                out.margin = sp.probe.margin;
            }
        }
        return out;
    };

    // IGNORE is `force` as a mode: the copper is written and the DRC is left to
    // name it. It does not even read the probe to decide.
    if (mode == ConflictMode::Ignore)
        return writePlain(true);

    // No conflict: every mode writes the segment as asked. This is what keeps
    // STOP byte-identical to the router that existed before this card.
    if (!blockedBy(out.probe) || mode == ConflictMode::Stop || force)
        return writePlain(force);

    // What is actually in the way, with ids and geometry. One collection serves
    // both negotiations below.
    std::vector<BlockingCopper> inTheWay;
    for (const BlockingCopper& bk :
         blockingCopper(doc, a, b, width, net, layer, classes, rules, matrix))
        if (bk.margin < -kDrcEps)
            inTheWay.push_back(bk);
    if (inTheWay.empty()) {
        out.detail = QStringLiteral("%1 mm to net %2 (%3), %4 mm required by the rules — and the "
                                    "obstacle could not be named, so nothing was negotiated")
                         .arg(out.probe.distance, 0, 'f', 4)
                         .arg(out.probe.netB)
                         .arg(out.probe.pair)
                         .arg(out.probe.required, 0, 'f', 4);
        return out;
    }

    // A POUR IS NOT A TRACK TO PUSH (PCB-POURS-D). The fill is copper that stops
    // where other copper starts: it is not displaced, it is CARVED — `placeSegment`
    // already does exactly that, re-measures the candidate on the board the carve
    // leaves, and puts the fill back if the copper does not survive. So a hop whose
    // only obstacles are carveable pours goes straight to that path in EVERY mode,
    // and the negotiation below never sees a pour it would have to refuse by
    // contract. A hop that also meets a track or a pad keeps the negotiating path
    // unchanged (and is still refused by name where a pour is among its obstacles).
    bool poursOnly = true;
    for (const BlockingCopper& bk : inTheWay) {
        const bool pour =
            bk.role == QLatin1String("region") || bk.role == QLatin1String("region_hole");
        QString why;
        if (!pour || !pcb::pourCanBeCarved(doc, bk.id, &why)) {
            poursOnly = false;
            break;
        }
    }
    if (poursOnly)
        return writePlain(false);

    // PCB-RT1b — AND A MIXED SET IS NOT A WALL EITHER. `poursOnly` above keeps the
    // pour-only hop on the carve path; a hop that meets the fill AND a track still
    // had the fill in its geometry, which is what made CROSS report a 15.9 mm
    // envelope and no barrel room on S5M0PCBA1. The negotiation below therefore sees
    // only the blockers that SURVIVE the carve — the ones placeSegment/placeVia would
    // still refuse after carving. A pour that cannot be carved stays in the set and
    // is refused by name below, as before.
    inTheWay.erase(std::remove_if(inTheWay.begin(), inTheWay.end(),
                                  [&](const BlockingCopper& bk) { return isCarveablePour(doc, bk); }),
                   inTheWay.end());
    if (inTheWay.empty())
        return writePlain(false);

    if (mode == ConflictMode::Walkaround) {
        // ---- WALKAROUND: a lateral dogleg around the whole blocking set, on the
        // nearer side. Nothing already laid is moved.
        const Vec2d d = b - a;
        const double len = d.length();
        const Vec2d u = d / len;
        const Vec2d n = u.perp();
        double lo = 0.0, hi = 0.0;
        bool any = false;
        for (const BlockingCopper& bk : inTheWay) {
            const double pad = bk.radius + bk.required + width / 2.0 + kConflictSafety;
            const auto widen = [&](double s) {
                lo = any ? std::min(lo, s - pad) : s - pad;
                hi = any ? std::max(hi, s + pad) : s + pad;
                any = true;
            };
            if (bk.circle) {
                widen((bk.points.front() - a).dot(n));
            } else {
                for (const Vec2d& p : bk.points)
                    widen((p - a).dot(n));
            }
        }
        // The offset line must sit entirely beyond the blocking set; the nearer
        // of the two sides is the one a hand would take.
        bool found = false;
        double t = 0.0;
        if (hi > kConflictSafety) {
            t = hi;
            found = true;
        }
        if (lo < -kConflictSafety && (!found || std::abs(lo) < std::abs(t))) {
            t = lo;
            found = true;
        }
        if (!found) {
            out.detail = QStringLiteral("no side is free: the blocking copper spans the candidate "
                                        "from %1 mm to %2 mm across it")
                             .arg(lo, 0, 'f', 4)
                             .arg(hi, 0, 'f', 4);
            return out;
        }
        if (std::abs(t) > kWalkaroundLimit) {
            out.detail = QStringLiteral("the detour would have to go %1 mm aside (limit %2 mm): "
                                        "refused rather than drawn")
                             .arg(std::abs(t), 0, 'f', 4)
                             .arg(kWalkaroundLimit, 0, 'f', 4);
            return out;
        }
        std::vector<Vec2d> pts{a, a + n * t, b + n * t, b};
        // Drop the pieces the dogleg makes degenerate (a zero offset, or a run
        // that starts where the connector lands).
        std::vector<Vec2d> path{a};
        for (const Vec2d& p : pts)
            if ((p - path.back()).lengthSq() > kTol * kTol)
                path.push_back(p);
        QString why;
        if (!plannedGeometryClears(doc, path, width, net, layer, classes, rules, matrix, why)) {
            out.detail = QStringLiteral("the %1 mm detour would %2")
                             .arg(std::abs(t), 0, 'f', 4)
                             .arg(why);
            return out;
        }
        // Every piece measured before the first one is written; a piece that
        // still refuses takes the written ones back, so a refusal writes nothing.
        // The reported margin is the DETOUR's, not the refused candidate's: what
        // the board now holds is what a report has to describe.
        out.marginMeasured = false;
        out.margin = 0.0;
        for (size_t i = 0; i + 1 < path.size(); ++i) {
            const SegmentPlacement sp = placeSegment(doc, path[i], path[i + 1], width, net,
                                                     layer, false, classes, rules, matrix);
            if (!sp.accepted) {
                for (const EntityId id : out.ids)
                    doc.removeEntity(id);
                out.ids.clear();
                out.length = 0.0;
                out.detail = QStringLiteral("the detour's piece %1 was refused by the probe: %2")
                                 .arg(int(i) + 1)
                                 .arg(sp.detail);
                return out;
            }
            out.ids.push_back(sp.id);
            out.length += (path[i + 1] - path[i]).length();
            if (sp.probe.measured)
                out.margin = out.marginMeasured ? std::min(out.margin, sp.probe.margin)
                                                : sp.probe.margin;
            out.marginMeasured = out.marginMeasured || sp.probe.measured;
        }
        out.accepted = true;
        out.walkedAround = true;
        out.detail = QStringLiteral("walked around: %1 mm aside, %2 segment(s) where one was asked")
                         .arg(std::abs(t), 0, 'f', 4)
                         .arg(int(out.ids.size()));
        return out;
    }

    if (mode == ConflictMode::Cross) {
        // ---- CROSS: through the obstruction, by the cheapest measured route.
        // Two routes, in the order the board's own measurement dictates: a wider
        // lateral dogleg (what clears most real cases — the single offset
        // WALKAROUND picks often lands in other copper), then a layer change (a
        // via pair and a run on another copper layer, the gesture a hand makes in
        // Altium). Nothing is written unless EVERY piece of the chosen route
        // passes the probe, barrels included.
        const Vec2d d = b - a;
        const double len = d.length();
        const Vec2d u = d / len;
        const Vec2d n = u.perp();

        // The extent of the blocking set, projected on one axis (mm from `a`):
        // on `n` it is the lateral envelope WALKAROUND reads, on `u` it is where
        // the obstruction starts and ends ALONG the hop.
        const auto extent = [&](const Vec2d& axis, double extra, double& lo, double& hi) {
            bool any = false;
            for (const BlockingCopper& bk : inTheWay) {
                const double pad = bk.radius + bk.required + width / 2.0 + extra + kConflictSafety;
                const auto widen = [&](double s) {
                    lo = any ? std::min(lo, s - pad) : s - pad;
                    hi = any ? std::max(hi, s + pad) : s + pad;
                    any = true;
                };
                if (bk.circle) {
                    widen((bk.points.front() - a).dot(axis));
                } else {
                    for (const Vec2d& p : bk.points)
                        widen((p - a).dot(axis));
                }
            }
            return any;
        };

        // Writes a whole path, each piece measured first; a piece the probe
        // refuses takes back everything this path already wrote, so a refusal
        // never leaves half a hop behind.
        const auto writePath = [&](const std::vector<Vec2d>& path) {
            std::vector<EntityId> written;
            double length = 0.0;
            int carvedPieces = 0;
            double carvedArea = 0.0;
            for (size_t i = 0; i + 1 < path.size(); ++i) {
                if ((path[i + 1] - path[i]).lengthSq() <= kTol * kTol)
                    continue;
                const SegmentPlacement sp = placeSegment(doc, path[i], path[i + 1], width, net,
                                                        layer, false, classes, rules, matrix);
                if (!sp.accepted) {
                    for (const EntityId id : written)
                        doc.removeEntity(id);
                    return std::pair<bool, QString>{false, sp.detail};
                }
                written.push_back(sp.id);
                length += (path[i + 1] - path[i]).length();
                if (sp.carved) {
                    ++carvedPieces;
                    carvedArea += sp.carvedArea;
                }
            }
            out.ids = written;
            out.length = length;
            out.carved = carvedPieces > 0;
            out.carvedArea = carvedArea;
            return std::pair<bool, QString>{!written.empty(), QString()};
        };

        const auto dedupe = [&](const std::vector<Vec2d>& pts) {
            std::vector<Vec2d> path;
            for (const Vec2d& p : pts)
                if (path.empty() || (p - path.back()).lengthSq() > kTol * kTol)
                    path.push_back(p);
            return path;
        };

        // ---- route 1: a WIDER DETOUR, both sides, growing offsets.
        double sideLo = 0.0, sideHi = 0.0;
        if (extent(n, 0.0, sideLo, sideHi)) {
            const bool nearIsHi = sideHi > kConflictSafety && !(sideLo < -kConflictSafety
                                                              && std::abs(sideLo) < sideHi);
            const double first = nearIsHi ? sideHi : sideLo;
            std::vector<double> offsets;
            for (const double k : {1.0, 1.5, 2.0, 3.0, 4.0}) {
                for (const double sign : {1.0, -1.0}) {
                    const double t = first * k * sign;
                    if (std::abs(t) < kConflictSafety || std::abs(t) > kWalkaroundLimit)
                        continue;
                    offsets.push_back(t);
                }
            }
            QString lastWhy;
            for (const double t : offsets) {
                const std::vector<Vec2d> path =
                    dedupe({a, a + n * t, b + n * t, b});
                QString why;
                if (!plannedGeometryClears(doc, path, width, net, layer, classes, rules, matrix,
                                           why)) {
                    lastWhy = why;
                    continue;
                }
                const auto written = writePath(path);
                if (!written.first) {
                    lastWhy = written.second;
                    continue;
                }
                out.accepted = true;
                out.crossDetour = true;
                out.marginMeasured = false;
                out.margin = 0.0;
                out.detail = QStringLiteral("crossed by a detour: %1 mm aside, %2 segment(s) — the "
                                            "single dogleg lands in copper, this one does not")
                                 .arg(std::abs(t), 0, 'f', 4)
                                 .arg(int(out.ids.size()));
                return out;
            }
            out.detail = QStringLiteral("no lateral offset clears the copper (the nearest side is "
                                        "%1 mm out, past the %2 mm limit, or the run lands in "
                                        "other copper: %3)")
                             .arg(std::abs(first), 0, 'f', 4)
                             .arg(kWalkaroundLimit, 0, 'f', 4)
                             .arg(lastWhy.isEmpty() ? QStringLiteral("no free run") : lastWhy);
            // NOT a return: a layer change may still cross it.
        }

        // ---- route 2: a LAYER CHANGE. The hop dives through a via just before
        // the obstruction, runs on another copper layer, and comes back up.
        const RouteStyle style = resolveRouteStyle(doc, classes, rules, net, layer);
        if (!(style.via.diameter > 0.0)) {
            if (out.detail.isEmpty())
                out.detail = QStringLiteral("no layer to cross to, and the board states no via "
                                            "size (RoutingVias)");
            else
                out.detail += QStringLiteral("; and the board states no via size (RoutingVias)");
            return out;
        }
        double alongLo = 0.0, alongHi = 0.0;
        if (!extent(u, style.via.diameter / 2.0, alongLo, alongHi)) {
            if (out.detail.isEmpty())
                out.detail = QStringLiteral("the candidate is blocked, but no obstacle could be "
                                            "measured along it");
            return out;
        }
        std::vector<int> alternatives;
        for (int n2 = 1; n2 <= 32; ++n2) {
            if (n2 == layer)
                continue;
            if (doc.layerByName(pcbLayerInfo(n2).name))
                alternatives.push_back(n2);
        }
        if (alternatives.empty()) {
            // A document that has not declared its stack is still an Altium board:
            // the two outer layers are where a through via lands.
            if (layer != 32)
                alternatives.push_back(32);
            if (layer != 1)
                alternatives.push_back(1);
        }
        // The two stations, moved outward along the hop until a barrel fits there
        // — never through the obstacle (the station leaves the envelope outward).
        const double inch = style.via.diameter + kConflictSafety;
        const double guard = std::min(0.05, len * 0.1);
        QString bestRefusal;
        int bestLayer = 0;
        for (const int alt : alternatives) {
            double s0 = 0.0, s1 = 0.0;
            bool laid = false;
            QString why;
            for (int k = 0; k < 3 && !laid; ++k) {
                s0 = alongLo - (inch * k) - kConflictSafety;
                s1 = alongHi + (inch * k) + kConflictSafety;
                if (s0 < guard || s1 > len - guard) {
                    why = QStringLiteral("the two barrels would not fit inside a %1 mm hop")
                              .arg(len, 0, 'f', 4);
                    break;
                }
                const Vec2d v1 = a + u * s0;
                const Vec2d v2 = a + u * s1;
                // Every piece is measured before the first is written — on the board
                // the CARVE will leave (PCB-RT1b): the fill this run crosses is
                // carved by placeSegment, so only a surviving blocker refuses it.
                const NegotiationProbe run =
                    segmentForNegotiation(doc, v1, v2, width, net, alt, classes, rules, matrix);
                if (run.blocked) {
                    why = QStringLiteral("the run on layer %1 would leave %2 mm to net %3 (%4), "
                                         "%5 mm required")
                              .arg(alt)
                              .arg(run.blocker.distance, 0, 'f', 4)
                              .arg(run.blocker.net)
                              .arg(run.blocker.pair)
                              .arg(run.blocker.required, 0, 'f', 4);
                    continue;
                }
                const NegotiationProbe q1 =
                    segmentForNegotiation(doc, a, v1, width, net, layer, classes, rules, matrix);
                if (q1.blocked) {
                    why = QStringLiteral("the run up to the first via would leave %1 mm to net %2 "
                                         "(%3), %4 mm required")
                              .arg(q1.blocker.distance, 0, 'f', 4)
                              .arg(q1.blocker.net)
                              .arg(q1.blocker.pair)
                              .arg(q1.blocker.required, 0, 'f', 4);
                    continue;
                }
                const NegotiationProbe q3 =
                    segmentForNegotiation(doc, v2, b, width, net, layer, classes, rules, matrix);
                if (q3.blocked) {
                    why = QStringLiteral("the run down from the second via would leave %1 mm to net "
                                         "%2 (%3), %4 mm required")
                              .arg(q3.blocker.distance, 0, 'f', 4)
                              .arg(q3.blocker.net)
                              .arg(q3.blocker.pair)
                              .arg(q3.blocker.required, 0, 'f', 4);
                    continue;
                }
                // The barrels, as the disk they are — the same question placeVia asks.
                bool barrelFits = true;
                for (const Vec2d& p : {v1, v2}) {
                    for (const int l : {layer, alt}) {
                        const NegotiationProbe bq = diskForNegotiation(
                            doc, p, style.via.diameter, net, l, classes, rules, matrix);
                        if (bq.blocked) {
                            why = QStringLiteral("a barrel would leave %1 mm to net %2 (%3), %4 mm "
                                                 "required on layer %5")
                                      .arg(bq.blocker.distance, 0, 'f', 4)
                                      .arg(bq.blocker.net)
                                      .arg(bq.blocker.pair)
                                      .arg(bq.blocker.required, 0, 'f', 4)
                                      .arg(l);
                            barrelFits = false;
                            break;
                        }
                    }
                    if (!barrelFits)
                        break;
                }
                if (!barrelFits)
                    continue;

                // Write: the two barrels, then the three pieces. Any refusal takes
                // the whole crossing back.
                std::vector<EntityId> made;
                const ViaPlacement vp1 = placeVia(doc, v1, net, layer, alt, style.via, classes,
                                                  rules, matrix, false);
                if (!vp1.accepted) {
                    why = vp1.detail;
                    continue;
                }
                made.push_back(vp1.id);
                const ViaPlacement vp2 = placeVia(doc, v2, net, layer, alt, style.via, classes,
                                                  rules, matrix, false);
                if (!vp2.accepted) {
                    for (const EntityId id : made)
                        doc.removeEntity(id);
                    why = vp2.detail;
                    continue;
                }
                made.push_back(vp2.id);
                // `writePath` only knows the route's own layer, so the three pieces
                // of a crossing are laid here, each on ITS layer.
                std::vector<EntityId> pieces;
                QString pieceWhy;
                double total = 0.0;
                // PCB-RT1b — what the crossing COST the fill. placeSegment/placeVia
                // carve a pour and carry the mm² back; a crossing that is silent about
                // them leaves the operator with no way to see the cut from the CLI.
                int carvedPieces = 0;
                double carvedArea = vp1.carvedArea + vp2.carvedArea;
                if (vp1.carved)
                    ++carvedPieces;
                if (vp2.carved)
                    ++carvedPieces;
                const std::vector<Vec2d> pts = dedupe({a, v1, v2, b});
                for (size_t i = 0; i + 1 < pts.size(); ++i) {
                    // 0: a→v1 on `layer`; 1: v1→v2 on `alt`; 2: v2→b on `layer`.
                    const int l = (i == 1) ? alt : layer;
                    const SegmentPlacement sp =
                        placeSegment(doc, pts[i], pts[i + 1], width, net, l, false, classes, rules,
                                     matrix);
                    if (!sp.accepted) {
                        pieceWhy = sp.detail;
                        break;
                    }
                    pieces.push_back(sp.id);
                    total += (pts[i + 1] - pts[i]).length();
                    if (sp.carved) {
                        ++carvedPieces;
                        carvedArea += sp.carvedArea;
                    }
                }
                if (!pieceWhy.isEmpty() || pieces.size() != pts.size() - 1) {
                    for (const EntityId id : pieces)
                        doc.removeEntity(id);
                    for (const EntityId id : made)
                        doc.removeEntity(id);
                    why = pieceWhy.isEmpty() ? QStringLiteral("a piece of the crossing was refused")
                                             : pieceWhy;
                    continue;
                }
                out.accepted = true;
                out.crossed = true;
                out.crossLayer = alt;
                out.viaIds = made;
                out.ids = pieces;
                out.length = total;
                out.marginMeasured = false;
                out.margin = 0.0;
                out.carved = carvedPieces > 0;
                out.carvedArea = carvedArea;
                out.detail = QStringLiteral("crossed: via pair %1-%2 at (%3, %4) and (%5, %6), "
                                            "the run laid on layer %7")
                                 .arg(layer)
                                 .arg(alt)
                                 .arg(v1.x, 0, 'f', 3)
                                 .arg(v1.y, 0, 'f', 3)
                                 .arg(v2.x, 0, 'f', 3)
                                 .arg(v2.y, 0, 'f', 3)
                                 .arg(alt);
                laid = true;
                bestLayer = alt;
            }
            if (laid)
                return out;
            if (bestRefusal.isEmpty())
                bestRefusal = why;
        }
        if (!out.detail.isEmpty())
            out.detail += QStringLiteral("; no layer change clears it either: ");
        out.detail += bestRefusal.isEmpty()
                          ? QStringLiteral("no other copper layer could carry the crossing")
                          : bestRefusal;
        (void)bestLayer;
        return out;
    }

    // ---- PUSHSHOVE: displace the blocking tracks, ends anchored, and write the
    // candidate only once the board - as the shove leaves it - passes.
    struct Applied {
        EntityId id;
        std::vector<PolyVertex> original;
        ShoveRecord record;
    };
    std::vector<Applied> applied;
    QString refusal;
    const Vec2d mid = (a + b) * 0.5;
    for (const BlockingCopper& bk : inTheWay) {
        if (applied.size() >= 4) {
            refusal = QStringLiteral("more than four tracks are in the way of one hop — the route "
                                     "is refused rather than cascading a shove");
            break;
        }
        // A POUR IS NOT A TRACK TO SHOVE (PCB-POURS-B). Its copper is the fill the
        // file states; displacing it is not a shove an operator could accept, and
        // the generic "not a straight two-vertex track" would blame the geometry
        // instead of naming what is actually in the way.
        if (bk.role == QLatin1String("region") || bk.role == QLatin1String("region_hole")) {
            refusal = QStringLiteral("%1 of net %2 is a COPPER POUR, not a track to push: its "
                                     "copper is the file's fill, so the route is refused here "
                                     "(%3 mm required by %4) — re-pour the zone or route "
                                     "elsewhere")
                          .arg(bk.label, bk.net)
                          .arg(bk.required, 0, 'f', 4)
                          .arg(bk.pair);
            break;
        }
        const TrackBox t = trackBox(doc, bk.id);
        if (!t.ok) {
            refusal = QStringLiteral("%1 of net %2 cannot be pushed: %3")
                          .arg(bk.label, bk.net, t.reason);
            break;
        }
        if (segmentsCross(a, b, t.a, t.b)) {
            refusal = QStringLiteral("%1 of net %2 runs ACROSS the candidate: displacing it would "
                                     "never clear a crossing (that needs the obstacle split around "
                                     "the route head, which this router does not do) — %3 mm "
                                     "required by %4")
                          .arg(bk.label, bk.net)
                          .arg(bk.required, 0, 'f', 4)
                          .arg(bk.pair);
            break;
        }
        const Vec2d u = (t.b - t.a).normalized();
        const Vec2d n = u.perp();
        const Vec2d away = (mid - t.a).dot(n) >= 0.0 ? n * -1.0 : n;
        const double delta = std::max(kConflictSafety, bk.required - bk.distance + kConflictSafety);
        if (delta > kWalkaroundLimit) {
            refusal = QStringLiteral("%1 of net %2 would have to move %3 mm, past the %4 mm this "
                                     "router will displace")
                          .arg(bk.label, bk.net)
                          .arg(delta, 0, 'f', 4)
                          .arg(kWalkaroundLimit, 0, 'f', 4);
            break;
        }
        const std::vector<Vec2d> planned{t.a, t.a + away * delta, t.b + away * delta, t.b};
        QString why;
        if (!plannedGeometryClears(doc, planned, t.width, bk.net, layer, classes, rules, matrix,
                                   why)) {
            refusal = QStringLiteral("%1 of net %2 has nowhere to go: %3 mm aside it would %4")
                          .arg(bk.label, bk.net)
                          .arg(delta, 0, 'f', 4)
                          .arg(why);
            break;
        }
        Applied ap;
        ap.id = bk.id;
        if (const auto* p = dynamic_cast<const PolylineEntity*>(doc.entity(bk.id)))
            ap.original = p->vertices();
        if (!writeVertices(doc, bk.id, polylineOf(planned))) {
            refusal = QStringLiteral("%1 of net %2 could not be modified").arg(bk.label, bk.net);
            break;
        }
        const ClearanceProbe after =
            probeSegment(doc, a, b, width, net, layer, classes, rules, matrix);
        if (blockedBy(after)) {
            writeVertices(doc, bk.id, ap.original); // it did not work: put it back
            refusal = QStringLiteral("%1 of net %2 pushed %3 mm aside still leaves %4 mm to net %5 "
                                     "(%6 mm required)")
                          .arg(bk.label, bk.net)
                          .arg(delta, 0, 'f', 4)
                          .arg(after.distance, 0, 'f', 4)
                          .arg(after.netB)
                          .arg(after.required, 0, 'f', 4);
            break;
        }
        ap.record.id = bk.id;
        ap.record.net = bk.net;
        ap.record.delta = delta;
        ap.record.before = bk.distance;
        ap.record.required = bk.required;
        applied.push_back(std::move(ap));
    }
    const auto restoreAll = [&]() {
        for (auto it = applied.rbegin(); it != applied.rend(); ++it)
            writeVertices(doc, it->id, it->original);
        applied.clear();
    };
    if (!refusal.isEmpty()) {
        // A refusal leaves the board exactly as it was: every displacement that
        // was applied to measure it is taken back, and nothing was written.
        restoreAll();
        out.detail = refusal;
        return out;
    }
    const ClearanceProbe final =
        probeSegment(doc, a, b, width, net, layer, classes, rules, matrix);
    if (blockedBy(final)) {
        restoreAll();
        out.detail = QStringLiteral("after pushing %1 track(s) the candidate still leaves %2 mm to "
                                    "net %3, %4 mm required")
                         .arg(int(applied.size()))
                         .arg(final.distance, 0, 'f', 4)
                         .arg(final.netB)
                         .arg(final.required, 0, 'f', 4);
        return out;
    }
    const SegmentPlacement sp =
        placeSegment(doc, a, b, width, net, layer, false, classes, rules, matrix);
    if (!sp.accepted) {
        restoreAll();
        out.detail = sp.detail;
        return out;
    }
    out.accepted = true;
    out.shoved = !applied.empty();
    out.ids.push_back(sp.id);
    out.length = (b - a).length();
    out.marginMeasured = final.measured;
    out.margin = final.margin;
    for (const Applied& ap : applied)
        out.shoves.push_back(ap.record);
    if (out.shoved)
        out.detail = QStringLiteral("pushed %1 track(s) aside: ").arg(int(applied.size()))
                     + [&] {
                           QStringList parts;
                           for (const Applied& ap : applied)
                               parts << QStringLiteral("%1 (%2 mm, %3 mm required)")
                                            .arg(ap.record.net)
                                            .arg(ap.record.delta, 0, 'f', 4)
                                            .arg(ap.record.required, 0, 'f', 4);
                           return parts.join(QStringLiteral(", "));
                       }();
    return out;
}



// ---------------------------------------------------------------- the gesture

RouteReport traceRoute(Document& doc, const RouteRequest& req, const NetClassSet& classes,
                       const RuleLibrary& rules, const ClearanceMatrix& matrix)
{
    RouteReport rep;
    rep.net = req.net;
    rep.layer = req.layer;
    rep.mode = req.conflict;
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
            const LaidSegment sp = placeSegmentInMode(doc, from, to, width, rep.net, layer,
                                                      req.conflict, req.force, classes, rules,
                                                      matrix);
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
            rep.segments += int(sp.ids.size());
            for (const EntityId id : sp.ids)
                rep.created.push_back(id);
            rep.length += sp.length;
            if (sp.walkedAround) {
                rep.walkarounds += 1;
                rep.walkaroundSegments += int(sp.ids.size()) - 1;
                rep.messages << QStringLiteral("segment (%1, %2) → (%3, %4) %5")
                                    .arg(from.x, 0, 'f', 3)
                                    .arg(from.y, 0, 'f', 3)
                                    .arg(to.x, 0, 'f', 3)
                                    .arg(to.y, 0, 'f', 3)
                                    .arg(sp.detail);
            }
            // CROSS (PCB-RT1): the hop went through. Counted apart from a
            // walkaround, because "it crossed" and "it went round" are different
            // answers to the same question — and the crossing's barrels belong to
            // the route's via list, so ONE undo and the DRC see them.
            if (sp.crossDetour) {
                rep.crossDetours += 1;
                rep.messages << QStringLiteral("segment (%1, %2) → (%3, %4) %5")
                                    .arg(from.x, 0, 'f', 3)
                                    .arg(from.y, 0, 'f', 3)
                                    .arg(to.x, 0, 'f', 3)
                                    .arg(to.y, 0, 'f', 3)
                                    .arg(sp.detail);
            }
            if (sp.crossed) {
                rep.crossings += 1;
                rep.crossedVias += int(sp.viaIds.size());
                rep.vias += int(sp.viaIds.size());
                for (const EntityId id : sp.viaIds)
                    rep.viasCreated.push_back(id);
                rep.crossRoutes << QStringLiteral("%1→%2 by %3 vias")
                                       .arg(layer)
                                       .arg(sp.crossLayer)
                                       .arg(int(sp.viaIds.size()));
                rep.messages << QStringLiteral("segment (%1, %2) → (%3, %4) %5")
                                    .arg(from.x, 0, 'f', 3)
                                    .arg(from.y, 0, 'f', 3)
                                    .arg(to.x, 0, 'f', 3)
                                    .arg(to.y, 0, 'f', 3)
                                    .arg(sp.detail);
            }
            if (sp.shoved) {
                for (const ShoveRecord& r : sp.shoves) {
                    rep.shoved += 1;
                    rep.shoves.push_back(r);
                    rep.messages << QStringLiteral("pushed a track of net %1 %2 mm aside (it left "
                                                   "%3 mm where %4 mm are required) to lay segment "
                                                   "(%5, %6) → (%7, %8)")
                                        .arg(r.net)
                                        .arg(r.delta, 0, 'f', 4)
                                        .arg(r.before, 0, 'f', 4)
                                        .arg(r.required, 0, 'f', 4)
                                        .arg(from.x, 0, 'f', 3)
                                        .arg(from.y, 0, 'f', 3)
                                        .arg(to.x, 0, 'f', 3)
                                        .arg(to.y, 0, 'f', 3);
                }
            }
            if (sp.marginMeasured) {
                if (rep.segments == int(sp.ids.size()) || sp.margin < rep.worstMargin) {
                    rep.worstMargin = sp.margin;
                    rep.worstMarginNet = sp.probe.netB;
                    rep.worstMarginRequired = sp.probe.required;
                }
                if (sp.ignored) {
                    rep.forced += 1;
                    rep.ignored += 1;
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
            // PCB-RT1b — THE CARVE IS COUNTED AND NAMED. placeSegment/placeVia return
            // the mm² of fill they removed; until now only `SegmentPlacement::detail`
            // carried it, and the route report dropped that line for a hop that was
            // simply laid. `PCBPOLY SHOW Z1` reads the same before and after a carve,
            // so this message is the only place the CLI can show the cut.
            if (sp.carved) {
                rep.carvedHops += 1;
                rep.carvedArea += sp.carvedArea;
                const bool alreadySaid = sp.walkedAround || sp.crossDetour || sp.crossed;
                if (!alreadySaid && !sp.detail.isEmpty())
                    rep.messages << QStringLiteral("segment (%1, %2) → (%3, %4) carved: %5")
                                        .arg(from.x, 0, 'f', 3)
                                        .arg(from.y, 0, 'f', 3)
                                        .arg(to.x, 0, 'f', 3)
                                        .arg(to.y, 0, 'f', 3)
                                        .arg(sp.detail);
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
    // Two tolerances, two questions (see kTrackNodeToleranceMm): the CLICK tolerance
    // says which end the press meant, the NODE tolerance says which vertices move.
    const double tol = tolerance > 0.0 ? tolerance : kTrackNodeToleranceMm;
    const bool atA = (e->vertices()[0].pos - from).length() <= tol;
    const bool atB = (e->vertices()[1].pos - from).length() <= tol;
    if (!atA && !atB) {
        rep.error = QStringLiteral("no endpoint of that track is at the given point");
        return rep;
    }
    const Vec2d anchor = atA ? e->vertices()[0].pos : e->vertices()[1].pos;

    // Drag every copper object of the SAME net and layer whose endpoint is at the
    // anchor: a route that bends there must bend with the move, or the copper
    // detaches from itself. The rule itself lives in ONE place (trackNodeAt) and
    // the END/SEGMENT gestures ask the same function — measured on S5M0PCBA1, the
    // two faces name the same followers on every one of the 1580 track ends.
    const TrackNode node = trackNodeAt(doc, anchor, net, layer, kTrackNodeToleranceMm, track);
    rep.ids.push_back(track);
    for (EntityId id : node.followers)
        rep.ids.push_back(id);
    // What CANNOT follow is named rather than silently left behind: a pad, a via,
    // an arc — the copper that stays at the old node, and therefore the reason the
    // gesture refuses this end (pcb/Drag.h).
    for (EntityId id : node.anchors) {
        const Entity* a = doc.entity(id);
        if (!a)
            continue;
        rep.warnings << QStringLiteral("%1 at (%2, %3) stays at the old node — an anchor, "
                                      "it does not follow")
                            .arg(anchorObjectName(*a))
                            .arg(anchor.x, 0, 'f', 3)
                            .arg(anchor.y, 0, 'f', 3);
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
            if ((v.pos - anchor).length() <= kTrackNodeToleranceMm) {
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
    out << QStringLiteral("  conflict   %1").arg(conflictModeName(r.mode));
    out << QStringLiteral("  written    %1 segment(s), %2 corner(s), %3 via(s); %4 mm of copper")
               .arg(r.segments)
               .arg(r.corners)
               .arg(r.vias)
               .arg(r.length, 0, 'f', 3);
    if (r.shoved > 0)
        out << QStringLiteral("  pushed     %1 existing track(s) aside — their ends stay anchored, "
                              "nothing was deleted")
                   .arg(r.shoved);
    if (r.walkarounds > 0)
        out << QStringLiteral("  walked     %1 hop(s) went around an obstacle instead, costing %2 "
                              "extra segment(s)")
                   .arg(r.walkarounds)
                   .arg(r.walkaroundSegments);
    if (r.crossDetours > 0)
        out << QStringLiteral("  crossed    %1 hop(s) cleared by a WIDER detour — the single "
                              "dogleg the rules imply landed in copper")
                   .arg(r.crossDetours);
    if (r.crossings > 0)
        out << QStringLiteral("  crossed    %1 hop(s) went THROUGH by a layer change, %2 via(s): %3")
                   .arg(r.crossings)
                   .arg(r.crossedVias)
                   .arg(r.crossRoutes.join(QStringLiteral(" · ")));
    if (r.ignored > 0)
        out << QStringLiteral("  ignored    %1 segment(s) written in spite of the probe (conflict "
                              "mode IGNORE) — PCBDRC names them")
                   .arg(r.ignored);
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
        out << QStringLiteral("  closest    %1 mm to net %2 — %3 mm required by the rules")
                   .arg(r.worstMargin + r.worstMarginRequired, 0, 'f', 4)
                   .arg(r.worstMarginNet)
                   .arg(r.worstMarginRequired, 0, 'f', 4);
    // PCB-RT1b — the carve, said out loud. `PCBPOLY SHOW` reads the same before and
    // after it, so this line is what makes the cut visible from the CLI at all.
    if (r.carvedHops > 0)
        out << QStringLiteral("  carved     %1 mm² of pour fill removed under %2 hop(s) of this "
                              "route — the clearance the Clearance rule asks for")
                   .arg(r.carvedArea, 0, 'f', 4)
                   .arg(r.carvedHops);
    for (const QString& m : r.messages)
        out << QStringLiteral("  · %1").arg(m);
    if (!r.error.isEmpty())
        out << QStringLiteral("  error      %1").arg(r.error);
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
