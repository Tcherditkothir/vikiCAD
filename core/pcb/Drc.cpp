#include "Drc.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

#include <QHash>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/Constraints.h"
#include "pcb/LayerTable.h"
#include "pcb/PadStack.h"

namespace viki {
namespace pcb {
namespace {

// Tolerance of ONE FILE UNIT (1/10 000 mil = 2.54e-5 mm, the quantum every
// coordinate in the file is a multiple of). A 45-degree route cannot land
// exactly on a nominal gap: the two boards' 4 mil clearances measure at
// 0.1015987..0.1015998 mm, i.e. within half a unit of 0.1016 mm, and Altium's
// own DRC passes them. One unit is therefore the resolution at which a
// measurement can disagree with the rule at all; a real breach is orders of
// magnitude larger (the smallest one this model can express is one unit).
// Exported (Drc.h) so the guardrails that predict this check use THIS number.
constexpr double kEps = kDrcToleranceMm;

double pointSegment(const Vec2d& p, const Vec2d& a, const Vec2d& b)
{
    const double vx = b.x - a.x, vy = b.y - a.y;
    const double len2 = vx * vx + vy * vy;
    if (len2 <= kEps)
        return std::hypot(p.x - a.x, p.y - a.y);
    double t = ((p.x - a.x) * vx + (p.y - a.y) * vy) / len2;
    t = std::max(0.0, std::min(1.0, t));
    return std::hypot(p.x - (a.x + t * vx), p.y - (a.y + t * vy));
}

bool segmentsCross(const Vec2d& a, const Vec2d& b, const Vec2d& c, const Vec2d& d)
{
    const auto cross = [](const Vec2d& o, const Vec2d& p, const Vec2d& q) {
        return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x);
    };
    const double d1 = cross(c, d, a), d2 = cross(c, d, b);
    const double d3 = cross(a, b, c), d4 = cross(a, b, d);
    return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0));
}

double segmentDistance(const Vec2d& a, const Vec2d& b, const Vec2d& c, const Vec2d& d)
{
    if (segmentsCross(a, b, c, d))
        return 0.0;
    return std::min({pointSegment(a, c, d), pointSegment(b, c, d), pointSegment(c, a, b),
                     pointSegment(d, a, b)});
}

// One copper object as the drawing holds it: a circle, or a stroked/closed
// polyline. `radius` is what the shape adds around its core segments.
struct Obj {
    EntityId id = kInvalidEntityId; // the entity this shape came from
    QString net;
    int layer = 0;
    QString role;
    QString label;
    bool circle = false;
    double radius = 0.0;
    std::vector<Vec2d> points; // circle: one point (the centre)
    std::vector<std::pair<Vec2d, Vec2d>> segments;
    // M9 — a pad's per-layer table (pcb/PadStack.h). `frame` is the pad AS DRAWN;
    // `stack` names the layers whose copper is not the drawn size. Both are empty
    // for every object that is not a pad with a table, so a board that carries
    // none measures exactly what it measured before.
    bool hasStack = false;
    PadFrame frame;
    PadStack stack;
    // PCB-M8v — a VIA is a plated barrel: the copper it carries exists on EVERY
    // copper layer between the two it joins (`pcb.via_layers`, "a-b"), not only
    // on the layer it is drawn from. Read once at collection, expanded into
    // `layersOf` below. 0/0 = not a via, or a via that states no span.
    int viaFrom = 0;
    int viaTo = 0;

    void build()
    {
        segments.clear();
        if (circle) {
            segments.push_back({points.front(), points.front()});
            return;
        }
        for (size_t i = 0; i + 1 < points.size(); ++i)
            segments.push_back({points[i], points[i + 1]});
    }
};

// The object as it is ON one copper layer. A pad whose table states another
// size on that layer is measured with THAT outline — the point of the whole
// card — and every other object is returned untouched.
struct Collected; // below: it owns the cache
const Obj& objOnLayer(Collected& c, size_t index, int layer);

double objDistance(const Obj& a, const Obj& b)
{
    double best = std::numeric_limits<double>::max();
    for (const auto& sa : a.segments) {
        for (const auto& sb : b.segments) {
            best = std::min(best, segmentDistance(sa.first, sa.second, sb.first, sb.second));
            if (best <= 0.0)
                return 0.0;
        }
    }
    return std::max(0.0, best - a.radius - b.radius);
}

bool copper(int layer) { return layer >= 1 && layer <= 32; }

// PCB-POURS-B — a POUR is the copper a zone holds: `region` is one island of the
// fill, `region_hole` one cut-out in it. Both are polylines of width 0 whose ring
// is the exact place the copper stops, which is all a boundary distance needs.
bool isPourRole(const QString& role)
{
    return role == QLatin1String("region") || role == QLatin1String("region_hole");
}

// The roles the clearance check measures. Named once so the object table and the
// pair loop cannot disagree about what counts as copper.
bool isMeasuredCopperRole(const QString& role)
{
    return role == QLatin1String("track") || role == QLatin1String("arc")
           || role == QLatin1String("via") || role == QLatin1String("pad")
           || role == QLatin1String("fill") || isPourRole(role);
}

// Pad layers: a pad sits on one copper layer, or on EVERY copper layer when the
// file writes the multi-layer code 74. THE rule lives in pcb/LayerTable.h since
// LIB-11 (the 3D copper asks the same question and must not answer differently).
std::vector<int> layerSetFor(int layer, const std::vector<int>& boardLayers)
{
    return copperLayersFor(layer, boardLayers);
}

QString padLabel(const Entity& e)
{
    const QString comp = e.extra().value(QStringLiteral("pcb.comp")).toString();
    const QString pad = e.extra().value(QStringLiteral("pcb.pad")).toString();
    if (comp.isEmpty() && pad.isEmpty())
        return QStringLiteral("pad");
    return QStringLiteral("%1.%2").arg(comp, pad);
}

// The matrix vocabulary is the reader's own `pcb.role` vocabulary: an arc is a
// track, exactly as ScopeSubject::isTrack already says.
ClearanceObject typeOfRole(const QString& role)
{
    if (role == QLatin1String("via"))
        return ClearanceObject::Via;
    if (role == QLatin1String("track") || role == QLatin1String("arc"))
        return ClearanceObject::Track;
    // A POUR IS A FILL in the matrix's vocabulary (pcb/ClearanceMatrix.h), not a
    // pad: before PCB-POURS-B a `region` fell through to Pad, which is also why
    // the polygon fill asked the chain about "pad/track" when it computed the
    // inset of a pour (pcb/Polygon.cpp passes role "region").
    if (isPourRole(role))
        return ClearanceObject::Fill;
    if (role == QLatin1String("fill"))
        return ClearanceObject::Fill;
    return ClearanceObject::Pad;
}

QString pairName(ClearanceObject a, ClearanceObject b)
{
    ClearanceEntry e;
    e.a = a;
    e.b = b;
    return e.pair();
}

// ---------------------------------------------------------- the object table
//
// Everything the two checks measure, collected ONCE from the `pcb.*` tags. This
// is the single place that decides what a copper object is; `runDrc` and the
// gloss guardrail (`probeSegment`, same file) both read it, so the candidate a
// gloss probes is measured by exactly the same rules as the board it joins.
struct Collected {
    std::vector<Obj> objects;
    std::vector<int> boardLayers;      // copper layers the board actually uses
    std::vector<std::vector<int>> layersOf; // per object, multi-layer pads expanded
    int multiPads = 0;
    int poursMeasured = 0;
    int poursSkipped = 0;
    int padsWithStack = 0;   // pads carrying a per-layer table
    int planePads = 0;       // pads declaring an antipad / thermal (plane connect)
    int viaLayers = 0;       // vias measured on every copper layer they join
    // Outlines built for the layers a pad's table names, keyed by (index, layer).
    // Built once per object and layer: the pair loop asks for the same shape
    // thousands of times and must not rebuild it.
    std::unordered_map<uint64_t, Obj> layerObjs;
};

const Obj& objOnLayer(Collected& c, size_t index, int layer)
{
    const Obj& o = c.objects[index];
    if (!o.hasStack)
        return o;
    const PadLayerEntry* e = o.stack.entryFor(layer);
    if (!e)
        return o;
    if (!e->hasSize)
        return o; // plane behaviour only: the copper is still the drawn size
    if (std::abs(e->size.w - o.frame.size.w) < 1e-6
        && std::abs(e->size.h - o.frame.size.h) < 1e-6)
        return o; // the table repeats the drawing for this layer
    const uint64_t key = (uint64_t(index) << 8) | uint64_t(layer & 0xFF);
    auto it = c.layerObjs.find(key);
    if (it != c.layerObjs.end())
        return it->second;

    Obj v = o;
    const PadGeometry g = padGeometry(o.frame.centre, e->size, o.frame.rotation, o.frame.shape);
    v.circle = g.circle;
    v.radius = g.radius;
    v.points.clear();
    if (g.circle) {
        v.points.push_back(g.centre);
    } else {
        v.points = g.outline;
        // PCB-POURS-B — CLOSE THE RING. `padGeometry` returns the boundary with
        // NO repeated first point (`PadStack.h`), and `Obj::build` only creates
        // the segments i→i+1, so the side from the last vertex back to the first
        // was MISSING for every pad whose copper on this layer comes from its
        // table. A missing side is not a rounding detail: a track could sit on
        // that side and the layer would read clean. The drawn pad needs no
        // closing here — collectObjects already repeats the first vertex of a
        // closed polyline.
        if (v.points.size() >= 3)
            v.points.push_back(v.points.front());
    }
    v.build();
    return c.layerObjs.emplace(key, std::move(v)).first->second;
}

void collectObjects(const Document& doc, Collected& c)
{
    for (EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        const QString role = x.value(QStringLiteral("pcb.role")).toString();
        if (role.isEmpty())
            continue;
        const QString net = x.value(QStringLiteral("pcb.net")).toString();
        const int layer = x.value(QStringLiteral("pcb.layer")).toInt(0);

        if (role == QLatin1String("designator"))
            continue;
        // A pour drawn WITHOUT a net (the Regions6 records on the mechanical
        // layers) is not copper for any check here — PCBDRC measures nets — so it
        // is counted as not measured and named in the report, never dropped in
        // silence.
        if (net.isEmpty()) {
            if (isPourRole(role))
                c.poursSkipped += 1;
            continue;
        }

        Obj o;
        o.id = id;
        o.net = net;
        o.layer = layer;
        o.role = role;
        if (role == QLatin1String("via")) {
            // The span the barrel actually joins. A via written by the router
            // carries it (`placeVia`, pcb/Route.cpp); the importer carries it
            // from the file's start/end layer fields.
            const QStringList lr = x.value(QStringLiteral("pcb.via_layers"))
                                       .toString()
                                       .split(QLatin1Char('-'));
            if (lr.size() == 2) {
                const int a = lr.at(0).toInt();
                const int b = lr.at(1).toInt();
                if (copper(a) && copper(b) && a != b) {
                    o.viaFrom = std::min(a, b);
                    o.viaTo = std::max(a, b);
                }
            }
        }

        if (const auto* circ = dynamic_cast<const CircleEntity*>(e)) {
            o.circle = true;
            o.radius = circ->radius();
            o.points.push_back(circ->center());
            o.label = role == QLatin1String("via")
                          ? QStringLiteral("via@%1").arg(net)
                          : padLabel(*e);
        } else if (const auto* p = dynamic_cast<const PolylineEntity*>(e)) {
            o.radius = p->width() / 2.0;
            for (const PolyVertex& v : p->vertices())
                o.points.push_back(v.pos);
            if (p->isClosed() && !o.points.empty())
                o.points.push_back(o.points.front());
            if (o.points.size() < 2)
                continue;
            o.label = padLabel(*e);
            if (o.label == QLatin1String("pad") && role != QLatin1String("pad"))
                o.label = role;
            // A pour's label names the ZONE it belongs to when it has one ("pour
            // Z1", "pour Z1 hole"): a violation that says "pour" and nothing else
            // sends the reader hunting, which is exactly what the ids are for.
            if (isPourRole(role)) {
                const QString zone = x.value(QStringLiteral("pcb.zone")).toString();
                const QString what = role == QLatin1String("region_hole")
                                         ? QStringLiteral("pour hole")
                                         : QStringLiteral("pour");
                o.label = zone.isEmpty() ? what : QStringLiteral("%1 %2").arg(what, zone);
            }
        } else {
            continue;
        }
        o.build();
        // A pad's per-layer table, when it has one. `padFrame` recovers what the
        // drawn outline means (centre, rotation, shape, size) so another layer's
        // outline can be built from it — the same function the commands use.
        if (role == QLatin1String("pad")) {
            const PadStack s = padStackOf(*e);
            if (!s.empty() && padFrame(*e, o.frame)) {
                o.hasStack = true;
                o.stack = s;
                c.padsWithStack += 1;
                for (const int layer : s.layers()) {
                    const PadLayerEntry* entry = s.entry(layer);
                    if (entry && (entry->hasAntipad || entry->thermal)) {
                        c.planePads += 1;
                        break;
                    }
                }
            }
        }
        c.objects.push_back(std::move(o));

        if (layer == 74)
            c.multiPads += 1;
    }

    // The copper layers a pad on the multi-layer code lives on: the ones the
    // board actually uses.
    for (const Obj& o : c.objects) {
        if (copper(o.layer) && std::find(c.boardLayers.begin(), c.boardLayers.end(), o.layer)
                                   == c.boardLayers.end())
            c.boardLayers.push_back(o.layer);
    }
    std::sort(c.boardLayers.begin(), c.boardLayers.end());
    if (c.boardLayers.empty())
        c.boardLayers = {1};

    c.layersOf.assign(c.objects.size(), {});
    for (size_t i = 0; i < c.objects.size(); ++i) {
        c.layersOf[i] = layerSetFor(c.objects[i].layer, c.boardLayers);
        // PCB-M8v — A VIA'S COPPER SITS ON EVERY LAYER IT JOINS. A 1-32 barrel
        // is drawn once, on the layer it starts from, and before this the check
        // only ever saw that one: a bottom-layer track could run along a barrel
        // and read "clean". The span comes from `pcb.via_layers`; the layers
        // kept are the BOARD'S own copper layers inside it, so a 1-32 via on a
        // two-layer board is measured on 1 and 32 — not on the 30 layers between
        // that carry no copper at all.
        if (c.objects[i].viaFrom > 0) {
            std::vector<int> span;
            for (const int layer : c.boardLayers) {
                if (layer >= c.objects[i].viaFrom && layer <= c.objects[i].viaTo)
                    span.push_back(layer);
            }
            if (span.size() >= 2) {
                c.layersOf[i] = std::move(span);
                c.viaLayers += 1;
            }
        }
        // A pad's table can put copper on a layer the pad's own code does not
        // name (an entry on MID2 of an SMD pad): that is what the table MEANS,
        // so the layer joins the set the pad is measured on.
        if (c.objects[i].hasStack) {
            const PadStack& s = c.objects[i].stack;
            const auto add = [&i, &c](int layer) {
                if (std::find(c.layersOf[i].begin(), c.layersOf[i].end(), layer)
                    == c.layersOf[i].end())
                    c.layersOf[i].push_back(layer);
            };
            for (const int layer : s.layers())
                if (copper(layer))
                    add(layer); // INNER (0) is not a layer: expanded just below
            if (s.hasEntry(PadStack::kInnerLayer))
                for (const int layer : c.boardLayers)
                    if (layer > 1 && layer < 32)
                        add(layer);
        }
    }
    for (auto& ls : c.layersOf)
        std::sort(ls.begin(), ls.end());

    // PCB-POURS-B — WHICH POURS ARE ACTUALLY MEASURED, now that the layers each
    // object sits on are known: a pour with a net that lands on no copper layer
    // (a Regions6 record on the mechanical layers that the file did give a net)
    // is not a clearance subject either, and saying "measured" about it would be
    // the same lie in the other direction.
    for (size_t i = 0; i < c.objects.size(); ++i) {
        if (!isPourRole(c.objects[i].role))
            continue;
        if (c.layersOf[i].empty())
            c.poursSkipped += 1;
        else
            c.poursMeasured += 1;
    }
}

// The rule a resolution names, found in the set that resolved it. A library
// resolves by (set, rule); the S6 flat set had no set axis.
const DesignRule* resolvedRule(const RuleLibrary& rules, const RuleResolution& res)
{
    if (const RuleSet* s = rules.byName(res.ruleSet))
        return s->rules.byName(res.ruleName);
    return nullptr;
}

// What the clearance chain answers for ONE pair: the rule that wins (with the
// set it came from), else the clearance matrix. `answered` is false when
// neither states a distance, in which case there is nothing to measure.
struct GapAnswer {
    bool answered = false;
    bool fromMatrix = false;
    bool matrixConflict = false;
    double gap = 0.0;
    QString pair;
    RuleResolution res;
};

GapAnswer requiredGap(const Obj& oa, const Obj& ob, int layer, const NetClassSet& classes,
                      const RuleLibrary& rules, const ClearanceMatrix& matrix)
{
    GapAnswer ans;
    const auto fillOf = [](const Obj& o) {
        return o.role == QLatin1String("fill") || isPourRole(o.role);
    };
    ScopeSubject sa;
    sa.net = oa.net;
    sa.netClass = classes.resolveNet(oa.net).className;
    sa.isPad = oa.role == QLatin1String("pad");
    sa.isVia = oa.role == QLatin1String("via");
    sa.isTrack = oa.role == QLatin1String("track") || oa.role == QLatin1String("arc");
    sa.isFill = fillOf(oa);
    // A pour is ALSO a region: the two flags say what the object is, so a rule
    // scoped `IsRegion` and a rule scoped `IsFill` both reach it instead of the
    // resolution silently depending on which flag the caller happened to set.
    sa.isRegion = isPourRole(oa.role);
    sa.layer = layer;
    ScopeSubject sb = sa;
    sb.net = ob.net;
    sb.netClass = classes.resolveNet(ob.net).className;
    sb.isPad = ob.role == QLatin1String("pad");
    sb.isVia = ob.role == QLatin1String("via");
    sb.isTrack = ob.role == QLatin1String("track") || ob.role == QLatin1String("arc");
    sb.isFill = fillOf(ob);
    sb.isRegion = isPourRole(ob.role);

    ans.pair = pairName(typeOfRole(oa.role), typeOfRole(ob.role));
    ans.res = rules.resolve(QStringLiteral("Clearance"), sa, sb);
    if (ans.res.found) {
        if (const DesignRule* rule = resolvedRule(rules, ans.res)) {
            ans.gap = rule->mm(QStringLiteral("GAP"), -1.0);
            if (ans.gap < 0.0)
                ans.gap = rule->mm(QStringLiteral("GENERICCLEARANCE"), 0.0);
        }
    }

    // THE LAST LINK: a pair no rule answered is measured against the clearance
    // matrix (pair of object types, optionally per layer). A pair a rule DID
    // answer is never re-answered here, so a matrix cannot move a measurement
    // the board's own rules already made.
    if (ans.gap <= 0.0) {
        const ClearanceMatrix::Match m =
            matrix.resolve(typeOfRole(oa.role), typeOfRole(ob.role), layer);
        if (m.conflict) {
            ans.matrixConflict = true;
            return ans;
        }
        if (!m.found || m.mm <= 0.0)
            return ans;
        ans.gap = m.mm;
        ans.fromMatrix = true;
    }
    ans.answered = true;
    return ans;
}

} // namespace

ClearanceRequirement requiredClearance(const NetClassSet& classes, const RuleLibrary& rules,
                                       const ClearanceMatrix& matrix, const QString& netA,
                                       const QString& roleA, const QString& netB,
                                       const QString& roleB, int layer)
{
    ClearanceRequirement out;
    Obj a;
    a.net = netA;
    a.role = roleA;
    a.layer = layer;
    Obj b;
    b.net = netB;
    b.role = roleB;
    b.layer = layer;
    const GapAnswer g = requiredGap(a, b, layer, classes, rules, matrix);
    out.pair = g.pair;
    out.fromMatrix = g.fromMatrix;
    out.conflict = g.matrixConflict || g.res.conflict;
    out.answered = g.answered;
    out.mm = g.gap;
    if (g.res.found) {
        out.rule = g.res.ruleName;
        out.ruleSet = g.res.ruleSet;
    }
    return out;
}

QString clearanceRequirementText(const ClearanceRequirement& r)
{
    if (r.conflict)
        return QStringLiteral("%1: the clearance matrix is AMBIGUOUS (two entries tied) — "
                              "PCBCLEARANCE names them")
            .arg(r.pair.isEmpty() ? QStringLiteral("pair") : r.pair);
    if (!r.answered)
        return QStringLiteral("%1: no Clearance rule and no matrix entry answered")
            .arg(r.pair.isEmpty() ? QStringLiteral("pair") : r.pair);
    if (r.fromMatrix)
        return QStringLiteral("%1 mm by the clearance matrix (%2)")
            .arg(r.mm, 0, 'f', 4)
            .arg(r.pair);
    return QStringLiteral("%1 mm by rule '%2'%3 (%4)")
        .arg(r.mm, 0, 'f', 4)
        .arg(r.rule)
        .arg(r.ruleSet.isEmpty() ? QString() : QStringLiteral(" of set '%1'").arg(r.ruleSet))
        .arg(r.pair);
}

DrcReport runDrc(const Document& doc, const NetClassSet& classes, const RuleLibrary& rules)
{
    return runDrc(doc, classes, rules, ClearanceMatrix());
}

DrcReport runDrc(const Document& doc, const NetClassSet& classes, const RuleLibrary& rules,
                 const ClearanceMatrix& matrix)
{
    DrcReport rep;

    // The rule a resolution names, found in the set that resolved it.
    const auto ruleOf = [&rules](const RuleResolution& res) -> const DesignRule* {
        return resolvedRule(rules, res);
    };

    // ---------------------------------------------------------------- collect
    Collected col;
    collectObjects(doc, col);
    rep.poursMeasured = col.poursMeasured;
    rep.poursSkipped = col.poursSkipped;
    const std::vector<Obj>& objects = col.objects;
    const std::vector<std::vector<int>>& layersOf = col.layersOf;
    const int multiPads = col.multiPads;
    rep.padsWithStack = col.padsWithStack;
    rep.planePads = col.planePads;
    rep.viaLayers = col.viaLayers;

    // ------------------------------------------------------------------ width
    // Constraints stated on the SCHEMATIC side travel with the project document
    // (pcb/Constraints.h). They are harvested once per run; a board that states
    // none pays nothing and takes the S6 path byte for byte.
    const SchConstraintSet schConstraints = harvestSchConstraints(doc);
    QHash<QString, bool> conflictsNamed;

    for (size_t i = 0; i < objects.size(); ++i) {
        const Obj& o = objects[i];
        if (o.role != QLatin1String("track") && o.role != QLatin1String("arc"))
            continue;
        if (layersOf[i].empty())
            continue;
        rep.widthObjects += 1;
        const double width = o.radius * 2.0;
        if (rep.narrowestTrack == 0.0 || (width > 0.0 && width < rep.narrowestTrack))
            rep.narrowestTrack = width;

        ScopeSubject s;
        s.net = o.net;
        s.netClass = classes.resolveNet(o.net).className;
        s.isTrack = true;
        s.layer = o.layer;
        const RuleResolution res = rules.resolve(QStringLiteral("Width"), s);
        if (!res.found) {
            rep.excludedRules = std::max(rep.excludedRules, int(res.excluded.size()));
        } else {
            if (res.conflict)
                rep.ambiguousRules += 1;
            rep.widthChecked += 1;
            rep.widthRule = res.ruleName;
            rep.widthRuleSet = res.ruleSet;
        }
        const DesignRule* rule = res.found ? ruleOf(res) : nullptr;
        double minWidth = rule ? rule->mm(QStringLiteral("MINLIMIT"), -1.0) : -1.0;
        const double maxWidth = rule ? rule->mm(QStringLiteral("MAXLIMIT"), -1.0) : -1.0;

        // The schematic side can give the object a lower bound the board never
        // states — and when the two DISAGREE the conflict is named, once per
        // subject, with both values, both origins and the winner.
        QString schemaOrigin;
        if (!schConstraints.empty()) {
            const EffectiveConstraint ec =
                resolveConstraint(schConstraints, rules, classes, QStringLiteral("width"), s);
            if (ec.conflict) {
                const QString key = o.net;
                if (!conflictsNamed.contains(key)) {
                    conflictsNamed.insert(key, true);
                    rep.constraintConflicts += 1;
                    rep.warnings << QStringLiteral("constraint conflict on net %1: %2")
                                        .arg(o.net, effectiveToText(ec, QString())
                                                       .join(QStringLiteral(" | ")));
                }
            }
            if (ec.found && ec.origin == ConstraintOrigin::Schema) {
                // No board rule answered: the schematic side is what checked this
                // object, and the counter says so.
                if (!res.found)
                    rep.widthChecked += 1;
                minWidth = ec.mm;
                schemaOrigin = ec.originText;
                rep.widthFromSchema += 1;
            }
        }
        if (minWidth <= 0.0 && maxWidth <= 0.0)
            continue;
        if (minWidth > 0.0 && width < minWidth - kEps) {
            rep.widthViolations += 1;
            if (int(rep.violations.size()) < 20) {
                DrcViolation v;
                v.check = QStringLiteral("width");
                v.idA = o.id; // the track itself: the panel can select and centre it
                v.rule = res.ruleName;
                v.netA = o.net;
                v.layer = o.layer;
                v.measured = width;
                v.required = minWidth;
                v.fromSchema = !schemaOrigin.isEmpty();
                v.schemaOrigin = schemaOrigin;
                v.detail = QStringLiteral("%1 on layer %2").arg(o.label).arg(o.layer);
                rep.violations.push_back(v);
            } else {
                rep.violationsNotListed += 1;
            }
        } else if (maxWidth > 0.0 && width > maxWidth + kEps) {
            rep.widthViolations += 1;
            if (int(rep.violations.size()) < 20) {
                DrcViolation v;
                v.check = QStringLiteral("width");
                v.idA = o.id;
                v.rule = res.ruleName;
                v.netA = o.net;
                v.layer = o.layer;
                v.measured = width;
                v.limit = maxWidth;
                v.upper = true;
                v.detail = QStringLiteral("%1 on layer %2").arg(o.label).arg(o.layer);
                rep.violations.push_back(v);
            } else {
                rep.violationsNotListed += 1;
            }
        }
    }

    // -------------------------------------------------------------- clearance
    // Bucket by layer, then compare every pair inside a bucket. Two objects of
    // the same net are not a clearance question (NETSCOPE=DifferentNets).
    QHash<int, std::vector<int>> perLayer;
    for (size_t i = 0; i < objects.size(); ++i) {
        const Obj& o = objects[i];
        if (!isMeasuredCopperRole(o.role))
            continue;
        for (int l : layersOf[i]) {
            perLayer[l].push_back(int(i));
            rep.clearanceObjects += 1;
        }
    }

    double bestClearance = std::numeric_limits<double>::max();
    for (auto it = perLayer.constBegin(); it != perLayer.constEnd(); ++it) {
        const std::vector<int>& ids = it.value();
        for (size_t a = 0; a + 1 < ids.size(); ++a) {
            for (size_t b = a + 1; b < ids.size(); ++b) {
                const Obj& oa = objects[size_t(ids[a])];
                const Obj& ob = objects[size_t(ids[b])];
                if (oa.net == ob.net)
                    continue;
                rep.clearancePairs += 1;
                // PCB-POURS-B — a pair one of whose sides is a pour. Counted so
                // that "pours measured" cannot be a number with nothing behind
                // it: a board with pours and 0 here is a dead path.
                if (isPourRole(oa.role) || isPourRole(ob.role))
                    rep.pourPairs += 1;

                // M9: measure each object AS IT IS ON THIS LAYER. For a pad with
                // a per-layer table that is a different outline from the drawn
                // one, which is exactly the case this card exists for.
                const int layer = it.key();
                const Obj& pa = objOnLayer(col, size_t(ids[a]), layer);
                const Obj& pb = objOnLayer(col, size_t(ids[b]), layer);
                const bool perLayer = &pa != &oa || &pb != &ob;
                if (perLayer)
                    rep.clearancePerLayer += 1;

                // The chain for this pair: the Clearance rule that wins (and
                // the set it came from), else the clearance matrix. `requiredGap`
                // is the ONE place that decides, so the gloss guardrail
                // (`probeSegment`) cannot disagree with this loop.
                const GapAnswer g = requiredGap(oa, ob, it.key(), classes, rules, matrix);
                const RuleResolution& res = g.res;
                if (res.found) {
                    if (res.conflict)
                        rep.ambiguousRules += 1;
                    rep.clearanceRule = res.ruleName;
                    rep.clearanceRuleSet = res.ruleSet;
                } else {
                    rep.excludedRules = std::max(rep.excludedRules, int(res.excluded.size()));
                }
                if (g.matrixConflict) {
                    rep.matrixConflicts += 1;
                    rep.ambiguousRules += 1;
                }
                if (!g.answered)
                    continue;
                const double gap = g.gap;
                const bool fromMatrix = g.fromMatrix;
                if (fromMatrix)
                    rep.matrixPairs += 1;

                const ClearanceObject ta = typeOfRole(oa.role);
                const ClearanceObject tb = typeOfRole(ob.role);

                const double d = objDistance(pa, pb);
                if (d < bestClearance) {
                    bestClearance = d;
                    rep.minClearance = d;
                    rep.minClearanceNets = QStringLiteral("%1 / %2").arg(oa.net, ob.net);
                    rep.minClearanceLayer = it.key();
                    rep.minClearancePair = pairName(ta, tb);
                }
                if (d < gap - kEps) {
                    rep.clearanceViolations += 1;
                    if (int(rep.violations.size()) < 20) {
                        DrcViolation v;
                        v.check = QStringLiteral("clearance");
                        v.idA = oa.id; // the PAIR, both ids: a clearance
                        v.idB = ob.id; // violation is about two objects
                        v.rule = fromMatrix ? QString() : res.ruleName;
                        v.ruleSet = fromMatrix ? QString() : res.ruleSet;
                        v.pair = pairName(ta, tb);
                        v.fromMatrix = fromMatrix;
                        v.netA = oa.net;
                        v.netB = ob.net;
                        v.layer = it.key();
                        v.measured = d;
                        v.required = gap;
                        v.detail = QStringLiteral("%1 vs %2 on layer %3%4")
                                       .arg(oa.label, ob.label)
                                       .arg(it.key())
                                       .arg(perLayer ? QStringLiteral(" (the pad's per-layer copper "
                                                                      "is what was measured)")
                                                     : QString());
                        rep.violations.push_back(v);
                    } else {
                        rep.violationsNotListed += 1;
                    }
                }
            }
        }
    }
    if (bestClearance == std::numeric_limits<double>::max())
        rep.minClearance = 0.0;

    if (multiPads > 0)
        rep.warnings.append(
            QStringLiteral("%1 through-hole pad(s) measured on every copper layer").arg(multiPads));
    // M9 — the per-layer tables, said out loud: how many pads carry one, how many
    // pairs were measured with it (a zero here on a board that HAS tables would
    // mean the path is dead), and the one thing this model still cannot measure.
    if (rep.padsWithStack > 0)
        rep.warnings.append(
            QStringLiteral("%1 pad(s) carry a per-layer table; %2 pair(s) measured with the copper "
                           "of the layer considered, not the drawn size")
                .arg(rep.padsWithStack)
                .arg(rep.clearancePerLayer));
    if (rep.planePads > 0)
        rep.warnings.append(
            QStringLiteral("%1 pad(s) declare a plane connection (antipad or thermal relief); the "
                           "plane's own copper is a pour, read as an outline, so that connection is "
                           "stored and reported but NOT measured")
                .arg(rep.planePads));
    // PCB-POURS-B — the pour counters, said out loud. The old warning ("regions
    // are read as outlines and cannot be measured") told the truth about a gap in
    // the check; it is replaced by a MEASURED count, and the limitation that
    // remains is named with it: a boundary distance cannot see an object lying
    // entirely inside a pour of another net.
    if (rep.poursMeasured > 0)
        rep.warnings.append(
            QStringLiteral("%1 pour object(s) measured as copper on their BOUNDARY (%2 pair(s) "
                           "involving a pour); an object lying entirely INSIDE a pour of another "
                           "net is not seen — that is a boundary distance's blind spot, not a pass")
                .arg(rep.poursMeasured)
                .arg(rep.pourPairs));
    if (rep.poursSkipped > 0)
        rep.warnings.append(QStringLiteral("%1 pour object(s) NOT measured: they carry no net, or "
                                           "they sit on no copper layer (Regions6 artwork)")
                                .arg(rep.poursSkipped));
    if (rep.excludedRules > 0)
        rep.warnings.append(
            QStringLiteral("%1 rule(s) not a candidate: scope function not evaluated by this model")
                .arg(rep.excludedRules));
    if (rep.ambiguousRules > 0)
        rep.warnings.append(QStringLiteral("%1 resolution(s) tied on priority — the winning rule is "
                                           "not decided")
                                .arg(rep.ambiguousRules));
    if (rep.matrixPairs > 0)
        rep.warnings.append(
            QStringLiteral("%1 pair(s) answered by the clearance matrix (no Clearance rule resolved "
                           "for them)")
                .arg(rep.matrixPairs));
    if (rep.matrixConflicts > 0)
        rep.warnings.append(QStringLiteral("%1 pair(s) tied inside the clearance matrix — no "
                                           "distance was chosen for them")
                                .arg(rep.matrixConflicts));
    return rep;
}

DrcReport runDrc(const Document& doc, const NetClassSet& classes, const DesignRuleSet& rules)
{
    RuleLibrary lib;
    RuleSet single;
    single.name = QStringLiteral("board");
    single.priority = 1;
    single.applied = true;
    single.rules = rules;
    lib.sets.push_back(std::move(single));
    DrcReport rep = runDrc(doc, classes, lib, ClearanceMatrix());
    // This overload never reported a set name; callers that expect none still
    // get none, so nothing they assert on moves.
    rep.widthRuleSet.clear();
    rep.clearanceRuleSet.clear();
    return rep;
}

// ---------------------------------------------------------------- guardrail

namespace {

// The ONE measurement loop: a candidate shape against the board, with the rule
// chain `requiredGap` decides. `probeSegment` (a capsule) and `probeDisk` (a
// barrel) both call it, so the two cannot drift apart.
ClearanceProbe probeShapes(const Document& doc, Obj& candidate, int layer,
                           const NetClassSet& classes, const RuleLibrary& rules,
                           const ClearanceMatrix& matrix)
{
    ClearanceProbe out;
    out.layer = layer;
    // The DRC only measures copper; a candidate on any other layer is not a
    // clearance question and the probe says so by staying unmeasured.
    if (!copper(layer))
        return out;

    Collected col;
    collectObjects(doc, col);

    double best = std::numeric_limits<double>::max();
    for (size_t i = 0; i < col.objects.size(); ++i) {
        const Obj& o = col.objects[i];
        if (o.net == candidate.net)
            continue;
        if (std::find(col.layersOf[i].begin(), col.layersOf[i].end(), layer)
            == col.layersOf[i].end())
            continue;
        const GapAnswer g = requiredGap(candidate, o, layer, classes, rules, matrix);
        if (!g.answered)
            continue;
        // The obstacle AS IT IS ON THIS LAYER: a pad with a per-layer table is
        // bigger or smaller there than the drawing says, and a probe that used
        // the drawn size would green-light a route the DRC will then refuse.
        const double d = objDistance(candidate, objOnLayer(col, i, layer));
        const double margin = d - g.gap;
        if (margin < best) {
            best = margin;
            out.measured = true;
            out.margin = margin;
            out.netB = o.net;
            out.pair = g.pair;
            out.roleB = o.role; // "region"/"region_hole" = a pour: copper that can be carved
            out.labelB = o.label;
            out.distance = d;
            out.required = g.gap;
        }
    }
    return out;
}

} // namespace

ClearanceProbe probeSegment(const Document& doc, const Vec2d& a, const Vec2d& b, double width,
                            const QString& net, int layer, const NetClassSet& classes,
                            const RuleLibrary& rules, const ClearanceMatrix& matrix)
{
    Obj candidate;
    candidate.net = net;
    candidate.layer = layer;
    candidate.role = QStringLiteral("track");
    candidate.label = QStringLiteral("gloss candidate");
    candidate.radius = width / 2.0;
    candidate.points = {a, b};
    candidate.build();
    return probeShapes(doc, candidate, layer, classes, rules, matrix);
}

ClearanceProbe probeDisk(const Document& doc, const Vec2d& p, double diameter, const QString& net,
                         int layer, const NetClassSet& classes, const RuleLibrary& rules,
                         const ClearanceMatrix& matrix)
{
    Obj candidate;
    candidate.net = net;
    candidate.layer = layer;
    // A via, not a track: the clearance matrix has a pair for it, and a barrel
    // asked as a track would be answered by the wrong row of the board's rules.
    candidate.role = QStringLiteral("via");
    candidate.label = QStringLiteral("via candidate");
    candidate.circle = true;
    candidate.radius = diameter / 2.0;
    candidate.points = {p};
    candidate.build();
    return probeShapes(doc, candidate, layer, classes, rules, matrix);
}

// Every object a candidate would break clearance against, WITH its id — the
// probe's own loop, kept beside it so the two cannot drift apart: both call
// `requiredGap` and `objDistance` on the same `collectObjects` table, so a
// shove planned here is judged by exactly the rule chain the DRC will run after.
// One body for every candidate shape (a track is a capsule, a barrel is a disk),
// so `blockingCopper` and `blockingDisk` cannot disagree about the board.
// `static`: the candidate is an internal `Obj`, so the helper has no business
// leaving this translation unit.
static std::vector<BlockingCopper> blockingShapes(const Document& doc, const Obj& candidate, int layer,
                                                  const NetClassSet& classes,
                                                  const RuleLibrary& rules,
                                                  const ClearanceMatrix& matrix)
{
    std::vector<BlockingCopper> out;
    if (!copper(layer))
        return out;

    Collected col;
    collectObjects(doc, col);

    for (size_t i = 0; i < col.objects.size(); ++i) {
        const Obj& o = col.objects[i];
        if (o.net == candidate.net)
            continue;
        if (std::find(col.layersOf[i].begin(), col.layersOf[i].end(), layer)
            == col.layersOf[i].end())
            continue;
        const GapAnswer g = requiredGap(candidate, o, layer, classes, rules, matrix);
        if (!g.answered)
            continue;
        const Obj& onLayer = objOnLayer(col, i, layer);
        const double d = objDistance(candidate, onLayer);
        BlockingCopper bc;
        bc.id = o.id;
        bc.net = o.net;
        bc.role = o.role;
        bc.label = o.label == QLatin1String("gloss candidate") ? o.role : o.label;
        bc.pair = g.pair.isEmpty() ? pairName(typeOfRole(candidate.role), typeOfRole(o.role))
                                   : g.pair;
        bc.distance = d;
        bc.required = g.gap;
        bc.margin = d - g.gap;
        bc.layer = layer;
        // The geometry a shove must respect is the one on THIS layer, not the
        // drawn one: the router moves an obstacle it could not see otherwise.
        bc.circle = onLayer.circle;
        bc.radius = onLayer.radius;
        bc.points = onLayer.points;
        out.push_back(std::move(bc));
    }
    std::sort(out.begin(), out.end(),
              [](const BlockingCopper& x, const BlockingCopper& y) { return x.margin < y.margin; });
    return out;
}

std::vector<BlockingCopper> blockingCopper(const Document& doc, const Vec2d& a, const Vec2d& b,
                                           double width, const QString& net, int layer,
                                           const NetClassSet& classes,
                                           const RuleLibrary& rules,
                                           const ClearanceMatrix& matrix)
{
    Obj candidate;
    candidate.net = net;
    candidate.layer = layer;
    candidate.role = QStringLiteral("track");
    candidate.label = QStringLiteral("router candidate");
    candidate.radius = width / 2.0;
    candidate.points = {a, b};
    candidate.build();
    return blockingShapes(doc, candidate, layer, classes, rules, matrix);
}

std::vector<BlockingCopper> blockingDisk(const Document& doc, const Vec2d& p, double diameter,
                                         const QString& net, int layer,
                                         const NetClassSet& classes, const RuleLibrary& rules,
                                         const ClearanceMatrix& matrix)
{
    Obj candidate;
    candidate.net = net;
    candidate.layer = layer;
    candidate.role = QStringLiteral("via");
    candidate.label = QStringLiteral("via candidate");
    candidate.circle = true;
    candidate.radius = diameter / 2.0;
    candidate.points = {p};
    candidate.build();
    return blockingShapes(doc, candidate, layer, classes, rules, matrix);
}

QString drcToText(const DrcReport& r, const QString& source)
{
    // A rule is named with the set it came from when the caller resolved
    // through a rule library; the S6 overload leaves the set empty.
    const auto named = [](const QString& rule, const QString& set) {
        return set.isEmpty() ? rule : QStringLiteral("%1 [%2]").arg(rule, set);
    };
    QStringList out;
    out << QStringLiteral("Design rule check of %1 (rules from the board)").arg(source);
    out << QStringLiteral("  width      %1 object(s) checked with rule '%2', %3 violation(s); "
                          "narrowest track %4 mm%5")
               .arg(r.widthChecked)
               .arg(named(r.widthRule, r.widthRuleSet))
               .arg(r.widthViolations)
               .arg(r.narrowestTrack, 0, 'f', 4)
               .arg(r.widthFromSchema > 0
                        ? QStringLiteral(", %1 of them against a schematic directive")
                              .arg(r.widthFromSchema)
                        : QString());
    out << QStringLiteral("  clearance  %1 object(s), %2 pair(s) of different nets, %3 violation(s); "
                          "rule '%4'%5")
               .arg(r.clearanceObjects)
               .arg(r.clearancePairs)
               .arg(r.clearanceViolations)
               .arg(named(r.clearanceRule, r.clearanceRuleSet))
               .arg(r.matrixPairs > 0
                        ? QStringLiteral(", %1 pair(s) from the clearance matrix").arg(r.matrixPairs)
                        : QString());
    out << QStringLiteral("  closest    %1 mm between %2 (%3 pair, layer %4)")
               .arg(r.minClearance, 0, 'f', 4)
               .arg(r.minClearanceNets.isEmpty() ? QStringLiteral("—") : r.minClearanceNets)
               .arg(r.minClearancePair.isEmpty() ? QStringLiteral("unknown") : r.minClearancePair)
               .arg(r.minClearanceLayer);
    // M8v — a via's copper is on every layer it joins; the count says the path
    // is open. Printed only when the board HAS such a barrel, so a board with no
    // via keeps exactly the report it printed before this card.
    if (r.viaLayers > 0)
        out << QStringLiteral("  via barrel  %1 via(s) measured on every copper layer they join")
                   .arg(r.viaLayers);
    // M9 — printed only when the board HAS per-layer tables, so a board without
    // one keeps exactly the report it printed before this card.
    if (r.padsWithStack > 0)
        out << QStringLiteral("  pad stack  %1 pad(s) with a per-layer table; %2 pair(s) measured "
                              "with the layer's own copper")
                   .arg(r.padsWithStack)
                   .arg(r.clearancePerLayer);
    // PCB-POURS-B — the pours, as a MEASURED count. Printed only when the board
    // has any, so a board without pours keeps exactly the report it printed
    // before this card.
    if (r.poursMeasured > 0 || r.poursSkipped > 0)
        out << QStringLiteral("  pours      %1 object(s) measured as copper, %2 pair(s) with a "
                              "pour; %3 object(s) not measured")
                   .arg(r.poursMeasured)
                   .arg(r.pourPairs)
                   .arg(r.poursSkipped);
    for (const DrcViolation& v : r.violations) {
        if (v.check == QLatin1String("width")) {
            // The bound is attributed to where it came from: a board rule named
            // with its set, or the schematic directive the project carries.
            const QString by = v.fromSchema
                                   ? v.schemaOrigin
                                   : QStringLiteral("rule '%1'").arg(named(v.rule, v.ruleSet));
            out << QStringLiteral("  %1 width %2 mm %3 %4 mm required by %5 (%6) on net %7")
                       .arg(v.upper ? QStringLiteral("too wide ") : QStringLiteral("too narrow"))
                       .arg(v.measured, 0, 'f', 6)
                       .arg(v.upper ? QStringLiteral(">") : QStringLiteral("<"))
                       .arg(v.upper ? v.limit : v.required, 0, 'f', 4)
                       .arg(by, v.detail, v.netA);
        } else {
            // A clearance violation names WHICH PAIR it came from and where the
            // required distance came from — a distance alone is not a diagnosis.
            const QString pair = v.pair.isEmpty() ? QStringLiteral("pair") : v.pair;
            const QString by = v.fromMatrix
                                   ? QStringLiteral("the clearance matrix")
                                   : QStringLiteral("'%1'").arg(named(v.rule, v.ruleSet));
            out << QStringLiteral("  clearance %1 %2 mm < %3 mm required by %4: %5")
                       .arg(pair)
                       .arg(v.measured, 0, 'f', 6)
                       .arg(v.required, 0, 'f', 6)
                       .arg(by, v.detail);
        }
    }
    if (r.violationsNotListed > 0)
        out << QStringLiteral("  ... %1 more violation(s) not listed").arg(r.violationsNotListed);
    for (const QString& w : r.warnings)
        out << QStringLiteral("  note: %1").arg(w);
    return out.join(QLatin1Char('\n'));
}

} // namespace pcb
} // namespace viki
