#include "pcb/Footcheck.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include <QStringList>

#include "pcb/Drc.h"
#include "pcb/LayerTable.h"
#include "pcb/PadStack.h"

namespace viki {
namespace pcb {
namespace {

constexpr double kDegToRad = M_PI / 180.0;

// ------------------------------------------------------------------ geometry
//
// A pad is reduced to the ONE shape the document draws for it, through
// pcb::padGeometry — the same builder the .PcbDoc reader and the DRC use, so
// "the pad's outline" cannot mean three different things in three files. The
// shapes that reach here (rectangle, octagon, stadium, circle) are all CONVEX,
// which is what makes the distance below exact rather than sampled.
struct Shape {
    bool circle = false;
    Vec2d centre;
    double radius = 0.0;
    std::vector<Vec2d> outline; // closed, first point NOT repeated
};

Shape shapeOf(const FootprintPad& pad)
{
    const PadGeometry g =
        padGeometry(pad.centre, pad.size, pad.rotationDeg * kDegToRad, pad.shape);
    Shape s;
    s.circle = g.circle;
    s.centre = g.centre;
    s.radius = g.radius;
    s.outline = g.outline;
    return s;
}

double pointSegment(const Vec2d& p, const Vec2d& a, const Vec2d& b)
{
    const Vec2d ab = b - a;
    const double len2 = ab.lengthSq();
    if (len2 <= 0.0)
        return p.distanceTo(a);
    double t = (p - a).dot(ab) / len2;
    t = std::max(0.0, std::min(1.0, t));
    return p.distanceTo(Vec2d{a.x + ab.x * t, a.y + ab.y * t});
}

// Ray casting: correct for any simple polygon, convex or not, and it needs no
// orientation convention — a block written by hand may wind either way.
bool insidePolygon(const Vec2d& p, const std::vector<Vec2d>& poly)
{
    if (poly.size() < 3)
        return false;
    bool in = false;
    const size_t n = poly.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const Vec2d& a = poly[i];
        const Vec2d& b = poly[j];
        if ((a.y > p.y) != (b.y > p.y)) {
            const double x = a.x + (p.y - a.y) / (b.y - a.y) * (b.x - a.x);
            if (p.x < x)
                in = !in;
        }
    }
    return in;
}

double segmentSegment(const Vec2d& a, const Vec2d& b, const Vec2d& c, const Vec2d& d)
{
    // Crossing segments are at distance 0; otherwise the minimum of the four
    // endpoint-to-segment distances is the answer (true for two segments).
    const auto side = [](const Vec2d& p, const Vec2d& q, const Vec2d& r) {
        return (q - p).cross(r - p);
    };
    const double d1 = side(a, b, c);
    const double d2 = side(a, b, d);
    const double d3 = side(c, d, a);
    const double d4 = side(c, d, b);
    if (((d1 > 0.0 && d2 < 0.0) || (d1 < 0.0 && d2 > 0.0))
        && ((d3 > 0.0 && d4 < 0.0) || (d3 < 0.0 && d4 > 0.0)))
        return 0.0;
    double best = pointSegment(a, c, d);
    best = std::min(best, pointSegment(b, c, d));
    best = std::min(best, pointSegment(c, a, b));
    best = std::min(best, pointSegment(d, a, b));
    return best;
}

double circleCircleDistance(const Shape& a, const Shape& b)
{
    return std::max(0.0, a.centre.distanceTo(b.centre) - a.radius - b.radius);
}

// Distance from a circle to a polygon: 0 when the centre is inside, else the
// closest edge minus the radius. Clamped at 0 — a negative distance is an
// overlap, and an overlap is a zero gap, not a negative one.
double circlePolygonDistance(const Shape& c, const Shape& p)
{
    if (insidePolygon(c.centre, p.outline))
        return 0.0;
    double best = std::numeric_limits<double>::infinity();
    const size_t n = p.outline.size();
    for (size_t i = 0; i < n; ++i)
        best = std::min(best, pointSegment(c.centre, p.outline[i], p.outline[(i + 1) % n]));
    return std::max(0.0, best - c.radius);
}

double polygonPolygonDistance(const Shape& a, const Shape& b)
{
    if (a.outline.size() < 3 || b.outline.size() < 3)
        return 0.0; // a degenerate outline is a defect, not a gap
    // Containment first: two nested outlines have no crossing edge, so the
    // edge-to-edge minimum alone would report a positive gap for a pad sitting
    // INSIDE the other — which is the worst case there is.
    for (const Vec2d& v : a.outline)
        if (insidePolygon(v, b.outline))
            return 0.0;
    for (const Vec2d& v : b.outline)
        if (insidePolygon(v, a.outline))
            return 0.0;
    double best = std::numeric_limits<double>::infinity();
    const size_t na = a.outline.size();
    const size_t nb = b.outline.size();
    for (size_t i = 0; i < na; ++i) {
        const Vec2d& a0 = a.outline[i];
        const Vec2d& a1 = a.outline[(i + 1) % na];
        for (size_t j = 0; j < nb; ++j)
            best = std::min(best,
                            segmentSegment(a0, a1, b.outline[j], b.outline[(j + 1) % nb]));
    }
    return best;
}

double shapeDistance(const Shape& a, const Shape& b)
{
    if (a.circle && b.circle)
        return circleCircleDistance(a, b);
    if (a.circle)
        return circlePolygonDistance(a, b);
    if (b.circle)
        return circlePolygonDistance(b, a);
    return polygonPolygonDistance(a, b);
}

// The axis-aligned box a pad occupies, measured on its DRAWN outline (a circle
// by its centre and radius, anything else by its vertices).
struct PadBox {
    double xMin = 0.0, yMin = 0.0, xMax = 0.0, yMax = 0.0;
};

PadBox padBox(const Shape& s)
{
    PadBox b;
    if (s.circle) {
        b.xMin = s.centre.x - s.radius;
        b.xMax = s.centre.x + s.radius;
        b.yMin = s.centre.y - s.radius;
        b.yMax = s.centre.y + s.radius;
        return b;
    }
    if (s.outline.empty())
        return b;
    b.xMin = b.xMax = s.outline.front().x;
    b.yMin = b.yMax = s.outline.front().y;
    for (const Vec2d& v : s.outline) {
        b.xMin = std::min(b.xMin, v.x);
        b.xMax = std::max(b.xMax, v.x);
        b.yMin = std::min(b.yMin, v.y);
        b.yMax = std::max(b.yMax, v.y);
    }
    return b;
}

// A PAD's copper layer: 1..32, or 74 — "every copper layer", which is what a
// through-hole pad states. `isCopperLayer` deliberately excludes 74 (it is not a
// layer, it is all of them), so asking it alone puts every through-hole pad
// outside the copper and makes the clearance check measure nothing — measured
// 2026-12-01 on an imported KiCad pin header: "2 pad(s) off the copper layers".
bool padOnCopper(int layer)
{
    return isCopperLayer(layer) || layer == 74;
}

// Two pads share a copper layer when they carry the same layer code, or when
// either states 74. Two pads on opposite sides never meet, so they are not a
// clearance pair.
bool shareCopper(int a, int b)
{
    if (!padOnCopper(a) || !padOnCopper(b))
        return false;
    return a == b || a == 74 || b == 74;
}

QString padName(const FootprintPad& p)
{
    return p.designator.isEmpty() ? QStringLiteral("?") : p.designator;
}

QString num(double v)
{
    // A value that rounds to zero prints "0.000", never "-0.000": two readings
    // of the same measurement must not differ by a sign of nothing.
    if (std::fabs(v) < 5e-4)
        v = 0.0;
    return QString::number(v, 'f', 3);
}

// RULE THRESHOLDS get four decimals. A clearance is stated in mils by the file
// that carries it (4 mil = 0.1016 mm), and a 3-decimal threshold can print a
// verdict its own numbers deny: a gap of 0.1015 mm and a rule of 0.1016 mm both
// read "0.102", so the FAIL would look like a lie. Distances stay at 3.
QString numThreshold(double v)
{
    if (std::fabs(v) < 5e-5)
        v = 0.0;
    return QString::number(v, 'f', 4);
}

// ------------------------------------------------------------------- checks

void checkClearance(const FootprintDefinition& def, const FootcheckOptions& options,
                    FootcheckCheck& c)
{
    c.id = FootcheckId::Clearance;
    if (!options.haveClearance) {
        c.verdict = FootcheckVerdict::NotJudged;
        c.summary = QStringLiteral("no clearance threshold: pass CLEARANCE <mm>, or open a board "
                                   "that states a Clearance rule — nothing was judged");
        return;
    }

    std::vector<const FootprintPad*> pads;
    int offCopper = 0;
    for (const FootprintPad& p : def.pads) {
        if (padOnCopper(p.layer))
            pads.push_back(&p);
        else
            ++offCopper;
    }

    int pairs = 0;
    bool haveSmallest = false;
    double smallest = 0.0;
    QString smallestPads;
    int sharedLayersNot = 0;
    for (size_t i = 0; i < pads.size(); ++i) {
        for (size_t j = i + 1; j < pads.size(); ++j) {
            if (!shareCopper(pads[i]->layer, pads[j]->layer)) {
                ++sharedLayersNot;
                continue;
            }
            ++pairs;
            const double d = shapeDistance(shapeOf(*pads[i]), shapeOf(*pads[j]));
            if (!haveSmallest || d < smallest) {
                haveSmallest = true;
                smallest = d;
                smallestPads = QStringLiteral("%1/%2").arg(padName(*pads[i]), padName(*pads[j]));
            }
            // The board DRC's own tolerance, in favour of the copper: a gap the
            // board would accept must not be refused by the library check.
            if (d < options.clearanceMm - kDrcToleranceMm) {
                ++c.failures;
                FootcheckFinding f;
                f.check = c.id;
                f.pads = QStringLiteral("%1/%2").arg(padName(*pads[i]), padName(*pads[j]));
                f.measured = d;
                f.threshold = options.clearanceMm;
                f.detail = QStringLiteral("pads '%1' and '%2': %3 mm < %4 mm (%5)")
                               .arg(padName(*pads[i]), padName(*pads[j]), num(d),
                                    numThreshold(options.clearanceMm),
                                    options.clearanceSource);
                c.findings.push_back(std::move(f));
            }
        }
    }
    c.measured = pairs;

    if (pairs == 0) {
        c.verdict = FootcheckVerdict::NotJudged;
        c.summary = QStringLiteral("0 pair(s) on a shared copper layer: nothing to measure");
    } else if (c.failures == 0) {
        c.verdict = FootcheckVerdict::Pass;
        c.summary = QStringLiteral("%1 pair(s) measured, smallest %2 mm between pads '%3' >= %4 mm "
                                   "(%5; tolerance %6 mm)")
                        .arg(pairs)
                        .arg(num(smallest), smallestPads, numThreshold(options.clearanceMm),
                             options.clearanceSource)
                        .arg(QString::number(kDrcToleranceMm, 'g', 3));
    } else {
        c.verdict = FootcheckVerdict::Fail;
        c.summary = QStringLiteral("%1 of %2 pair(s) below %3 mm (%4)")
                        .arg(c.failures)
                        .arg(pairs)
                        .arg(numThreshold(options.clearanceMm), options.clearanceSource);
    }
    if (offCopper > 0) {
        c.summary += QStringLiteral("; %1 pad(s) off the copper layers not measured").arg(offCopper);
    }
    if (sharedLayersNot > 0) {
        c.summary += QStringLiteral("; %1 pair(s) on opposite sides not compared")
                         .arg(sharedLayersNot);
    }
}

void checkHole(const FootprintDefinition& def, const FootcheckOptions& options, FootcheckCheck& c)
{
    c.id = FootcheckId::Hole;
    // THE TWO KINDS OF HOLE (card LIB-9). A drill whose source states "plated"
    // must fit inside its copper, as it always did. A BARE hole states no
    // annular ring at all — Altium's `plated=0` and KiCad's `np_thru_hole` are
    // the same fact — so judging it by the ring rule would refuse a good
    // footprint, which is exactly the fault LIB-7 measured on two real
    // UltraLibrarian packages. Both kinds are counted and named in the summary,
    // so the line says which case the check saw.
    int bareHoles = 0;
    QStringList barePads;
    for (const FootprintPad& p : def.pads) {
        if (p.holeMm <= 0.0)
            continue;
        if (!p.plated) {
            ++bareHoles;
            barePads << padName(p);
            continue;
        }
        ++c.measured;
        // The largest circle the drawn copper contains: the shorter side. A
        // hole wider than that has no annular ring on at least one axis.
        const double padDiameter = std::min(p.size.w, p.size.h);
        const double limit = padDiameter - options.holeMarginMm;
        if (p.holeMm > limit) {
            ++c.failures;
            FootcheckFinding f;
            f.check = c.id;
            f.pads = padName(p);
            f.measured = p.holeMm;
            f.threshold = limit;
            f.detail = QStringLiteral("pad '%1': hole %2 mm > pad %3 mm - margin %4 mm = %5 mm")
                           .arg(padName(p), num(p.holeMm), num(padDiameter),
                                num(options.holeMarginMm), num(limit));
            c.findings.push_back(std::move(f));
        }
    }
    QString bareNote;
    if (bareHoles > 0) {
        bareNote = QStringLiteral("%1 non-plated hole(s) '%2': no annular ring is expected")
                       .arg(bareHoles)
                       .arg(barePads.join(QLatin1String("', '")));
    }
    if (c.measured == 0) {
        c.verdict = FootcheckVerdict::NotJudged;
        c.summary = bareHoles > 0
                        ? bareNote + QStringLiteral(" — nothing to judge")
                        : QStringLiteral("no through-hole pad: no drill to compare");
        return;
    }
    if (c.failures == 0) {
        c.verdict = FootcheckVerdict::Pass;
        c.summary = QStringLiteral("%1 through-hole pad(s): every hole fits inside its pad "
                                   "(margin %2 mm)")
                        .arg(c.measured)
                        .arg(num(options.holeMarginMm));
    } else {
        c.verdict = FootcheckVerdict::Fail;
        c.summary = QStringLiteral("%1 of %2 through-hole pad(s) wider than their copper "
                                   "(margin %3 mm)")
                        .arg(c.failures)
                        .arg(c.measured)
                        .arg(num(options.holeMarginMm));
    }
    if (bareHoles > 0)
        c.summary += QStringLiteral("; ") + bareNote;
}

// LIB-10: the courtyard's layer as a human reads it. "MECH15"/"MECH16" are the
// project's compact fields for Altium's Mechanical 15/16 — the two layers a real
// vendor draws a courtyard (or a body) on; a KiCad courtyard states its own name
// (F.CrtYd/B.CrtYd) and is reported as it is. An older bag states no layer, and
// then no report pretends to know which one was read.
QString courtyardLayerLabel(const QString& field)
{
    if (field == QLatin1String("MECH15"))
        return QStringLiteral("Mechanical 15");
    if (field == QLatin1String("MECH16"))
        return QStringLiteral("Mechanical 16");
    return field;
}

void checkCourtyard(const FootprintDefinition& def, FootcheckCheck& c)
{
    c.id = FootcheckId::Courtyard;
    const double w = def.entry.courtyardW;
    const double h = def.entry.courtyardH;
    double padsW = 0.0;
    double padsH = 0.0;
    if (!def.pads.empty()) {
        double xMin = 0.0, xMax = 0.0, yMin = 0.0, yMax = 0.0;
        bool first = true;
        for (const FootprintPad& p : def.pads) {
            const PadBox b = padBox(shapeOf(p));
            if (first) {
                xMin = b.xMin;
                xMax = b.xMax;
                yMin = b.yMin;
                yMax = b.yMax;
                first = false;
            } else {
                xMin = std::min(xMin, b.xMin);
                xMax = std::max(xMax, b.xMax);
                yMin = std::min(yMin, b.yMin);
                yMax = std::max(yMax, b.yMax);
            }
        }
        padsW = xMax - xMin;
        padsH = yMax - yMin;
    }

    if (w <= 0.0 || h <= 0.0) {
        c.verdict = FootcheckVerdict::Fail;
        c.measured = 0;
        c.failures = 1;
        FootcheckFinding f;
        f.check = c.id;
        f.measured = 0.0;
        f.threshold = 0.0;
        f.detail = QStringLiteral("no courtyard stated (w %1 mm, h %2 mm): the pads occupy %3 x %4 "
                                  "mm and there is nothing to contain them")
                       .arg(num(w), num(h), num(padsW), num(padsH));
        c.findings.push_back(std::move(f));
        c.summary = QStringLiteral("no courtyard stated (w %1 mm, h %2 mm)").arg(num(w), num(h));
        return;
    }

    // WHERE the rectangle is. A block that states the min corner (both import
    // bridges do, card LIB-6) is taken as it is; one that states only w/h — the
    // shipped R_0603/SOT23, and every .vkd written before this card — is taken
    // as CENTRED ON THE ANCHOR, and the report says which of the two it did.
    const bool stated = def.entry.courtyardOrigin;
    const double x0 = stated ? def.entry.courtyardX : -w / 2.0;
    const double y0 = stated ? def.entry.courtyardY : -h / 2.0;
    const double x1 = x0 + w;
    const double y1 = y0 + h;
    const QString rectangle =
        stated ? QStringLiteral("x[%1,%2] y[%3,%4] (%5 x %6 mm)")
                     .arg(num(x0), num(x1), num(y0), num(y1), num(w), num(h))
               : QStringLiteral("%1 x %2 mm (assumed centred on the anchor)").arg(num(w), num(h));
    // WHICH LAYER it was read from (card LIB-10). The format states no courtyard
    // flag, so "the rectangle" alone hides a real difference between vendors:
    // Altium's own libraries draw it on Mechanical 15, UltraLibrarian on 16.
    const QString layer = courtyardLayerLabel(def.entry.courtyardLayer);
    const QString where = layer.isEmpty() ? rectangle
                                          : QStringLiteral("%1, %2").arg(layer, rectangle);
    // A fallback is named too: the control says which rectangle it did NOT use,
    // so a vendor whose Mechanical 15 really is too small cannot be silenced.
    const QString swapped =
        def.entry.courtyardRejectedLayer.isEmpty()
            ? QString()
            : QStringLiteral("; read on %1 (%2 does not contain the pads)")
                  .arg(layer, courtyardLayerLabel(def.entry.courtyardRejectedLayer));

    if (def.pads.empty()) {
        c.verdict = FootcheckVerdict::NotJudged;
        c.summary = QStringLiteral("courtyard %1 stated, but 0 pad(s): nothing to contain").arg(where);
        return;
    }

    double tightest = std::numeric_limits<double>::infinity();
    for (const FootprintPad& p : def.pads) {
        ++c.measured;
        const PadBox b = padBox(shapeOf(p));
        tightest = std::min(tightest, std::min(b.xMin - x0, x1 - b.xMax));
        tightest = std::min(tightest, std::min(b.yMin - y0, y1 - b.yMax));
        QString side;
        double reached = 0.0;
        double edge = 0.0;
        if (b.xMax > x1 + kFootcheckToleranceMm) {
            side = QStringLiteral("right edge");
            reached = b.xMax;
            edge = x1;
        } else if (b.xMin < x0 - kFootcheckToleranceMm) {
            side = QStringLiteral("left edge");
            reached = b.xMin;
            edge = x0;
        } else if (b.yMax > y1 + kFootcheckToleranceMm) {
            side = QStringLiteral("top edge");
            reached = b.yMax;
            edge = y1;
        } else if (b.yMin < y0 - kFootcheckToleranceMm) {
            side = QStringLiteral("bottom edge");
            reached = b.yMin;
            edge = y0;
        } else {
            continue;
        }
        ++c.failures;
        FootcheckFinding f;
        f.check = c.id;
        f.pads = padName(p);
        f.measured = reached;
        f.threshold = edge;
        f.detail = QStringLiteral("pad '%1' reaches %2 mm on the %3, outside the courtyard %4 whose "
                                  "%5 is %6 mm")
                       .arg(padName(p), num(reached), side, where, side, num(edge));
        c.findings.push_back(std::move(f));
    }

    if (c.failures == 0) {
        c.verdict = FootcheckVerdict::Pass;
        c.summary = QStringLiteral("%1 contains all %2 pad(s); tightest margin %3 mm%4")
                        .arg(where)
                        .arg(c.measured)
                        .arg(num(tightest))
                        .arg(swapped);
    } else {
        c.verdict = FootcheckVerdict::Fail;
        c.summary = QStringLiteral("%1 of %2 pad(s) outside the courtyard %3%4")
                        .arg(c.failures)
                        .arg(c.measured)
                        .arg(where, swapped);
    }
}

void checkPad1(const FootprintDefinition& def, FootcheckCheck& c)
{
    c.id = FootcheckId::Pad1;
    int ones = 0;
    QStringList designators;
    for (const FootprintPad& p : def.pads) {
        designators << (p.designator.isEmpty() ? QStringLiteral("?") : p.designator);
        if (p.designator.trimmed() == QLatin1String("1"))
            ++ones;
    }
    c.measured = ones;
    if (ones == 1) {
        c.verdict = FootcheckVerdict::Pass;
        c.summary = QStringLiteral("pad '1' present exactly once");
        return;
    }
    c.verdict = FootcheckVerdict::Fail;
    c.failures = 1;
    FootcheckFinding f;
    f.check = c.id;
    f.pads = QStringLiteral("1");
    f.measured = ones;
    f.threshold = 1.0;
    f.detail = QStringLiteral("pad '1' is stated %1 time(s), exactly one is required (designators: "
                              "%2)")
                   .arg(ones)
                   .arg(designators.isEmpty() ? QStringLiteral("none")
                                              : designators.join(QStringLiteral(", ")));
    c.findings.push_back(std::move(f));
    c.summary = QStringLiteral("pad '1' is stated %1 time(s), exactly one is required").arg(ones);
}

void checkHeight(const FootprintDefinition& def, const FootcheckModel& model, FootcheckCheck& c)
{
    c.id = FootcheckId::Height;
    const double declared = def.entry.heightMm;
    switch (model.state) {
    case FootcheckModel::State::NotStated:
        c.verdict = FootcheckVerdict::NotJudged;
        c.summary = QStringLiteral("no 3D model stated: nothing to compare the declared %1 mm with")
                        .arg(num(declared));
        return;
    case FootcheckModel::State::Failed:
        // A model that is STATED but does not resolve leaves this control with
        // nothing to measure — so it is NOT JUDGED, with the reason named, and
        // it is not a pass: the reference's refusal belongs to FOOTPRINT3D,
        // which refuses it by name. Measured 2026-12-01 on a KiCad pin header:
        // its path states ${KICAD9_3DMODEL_DIR}, which this build resolves
        // nowhere, and a library is full of those — refusing every one of them
        // here would be a control that lies about the footprints it reads.
        c.verdict = FootcheckVerdict::NotJudged;
        c.measured = 0;
        c.summary = QStringLiteral("model '%1' does not resolve (%2): the declared height %3 mm "
                                   "cannot be confronted")
                        .arg(model.path, model.error, num(declared));
        return;
    case FootcheckModel::State::Measured:
        break;
    }

    c.measured = 1;
    if (declared <= 0.0) {
        c.verdict = FootcheckVerdict::Fail;
        c.failures = 1;
        FootcheckFinding f;
        f.check = c.id;
        f.measured = model.heightMm;
        f.threshold = 0.0;
        f.detail = QStringLiteral("the footprint declares no height (0.000 mm) while the model '%1' "
                                  "measures %2 mm")
                       .arg(model.path, num(model.heightMm));
        c.findings.push_back(std::move(f));
        c.summary = QStringLiteral("no declared height against a model that measures %1 mm")
                        .arg(num(model.heightMm));
        return;
    }

    const double delta = model.heightMm - declared;
    if (std::fabs(delta) > model.toleranceMm) {
        c.verdict = FootcheckVerdict::Fail;
        c.failures = 1;
        FootcheckFinding f;
        f.check = c.id;
        f.measured = std::fabs(delta);
        f.threshold = model.toleranceMm;
        f.detail = QStringLiteral("declared %1 mm vs model '%2' %3 mm: delta %4%5 mm > tolerance %6 "
                                  "mm")
                       .arg(num(declared), model.path, num(model.heightMm),
                            delta >= 0.0 ? QStringLiteral("+") : QStringLiteral(""),
                            num(std::fabs(delta)), num(model.toleranceMm));
        c.findings.push_back(std::move(f));
        c.summary = QStringLiteral("declared %1 mm vs model %2 mm: delta %3 mm > tolerance %4 mm")
                        .arg(num(declared), num(model.heightMm), num(delta),
                             num(model.toleranceMm));
    } else {
        c.verdict = FootcheckVerdict::Pass;
        c.summary = QStringLiteral("declared %1 mm vs model '%2' %3 mm: delta %4 mm <= tolerance %5 "
                                   "mm")
                        .arg(num(declared), model.path, num(model.heightMm), num(delta),
                             num(model.toleranceMm));
    }
}

} // namespace

QString footcheckIdToken(FootcheckId id)
{
    switch (id) {
    case FootcheckId::Clearance:
        return QStringLiteral("clearance");
    case FootcheckId::Hole:
        return QStringLiteral("hole");
    case FootcheckId::Courtyard:
        return QStringLiteral("courtyard");
    case FootcheckId::Pad1:
        return QStringLiteral("pad1");
    case FootcheckId::Height:
        return QStringLiteral("height");
    }
    return QStringLiteral("?");
}

QString footcheckVerdictToken(FootcheckVerdict v)
{
    switch (v) {
    case FootcheckVerdict::Pass:
        return QStringLiteral("pass");
    case FootcheckVerdict::Fail:
        return QStringLiteral("FAIL");
    case FootcheckVerdict::NotJudged:
        return QStringLiteral("n/a");
    }
    return QStringLiteral("?");
}

int FootcheckReport::passed() const
{
    int n = 0;
    for (const FootcheckCheck& c : checks)
        if (c.verdict == FootcheckVerdict::Pass)
            ++n;
    return n;
}

int FootcheckReport::failed() const
{
    int n = 0;
    for (const FootcheckCheck& c : checks)
        if (c.verdict == FootcheckVerdict::Fail)
            ++n;
    return n;
}

int FootcheckReport::notJudged() const
{
    int n = 0;
    for (const FootcheckCheck& c : checks)
        if (c.verdict == FootcheckVerdict::NotJudged)
            ++n;
    return n;
}

int FootcheckReport::failures() const
{
    int n = 0;
    for (const FootcheckCheck& c : checks)
        n += c.failures;
    return n;
}

FootcheckReport checkFootprint(const FootprintDefinition& def, const FootcheckOptions& options,
                               const FootcheckModel& model)
{
    FootcheckReport r;
    r.name = def.entry.name;
    r.file = def.entry.file;
    r.loaded = def.ok;
    r.error = def.error;
    r.pads = int(def.pads.size());
    r.declaredHeightMm = def.entry.heightMm;
    r.courtyardW = def.entry.courtyardW;
    r.courtyardH = def.entry.courtyardH;
    r.courtyardX = def.entry.courtyardX;
    r.courtyardY = def.entry.courtyardY;
    r.courtyardOrigin = def.entry.courtyardOrigin;
    if (!def.ok) {
        // A .vkd that cannot be read is refused by name, not judged on a
        // footprint that was never loaded.
        return r;
    }
    r.checks.resize(5);
    checkClearance(def, options, r.checks[0]);
    checkHole(def, options, r.checks[1]);
    checkCourtyard(def, r.checks[2]);
    checkPad1(def, r.checks[3]);
    checkHeight(def, model, r.checks[4]);
    return r;
}

const FootcheckCheck* footcheckCheck(const FootcheckReport& report, FootcheckId id)
{
    for (const FootcheckCheck& c : report.checks)
        if (c.id == id)
            return &c;
    return nullptr;
}

QString footcheckToText(const FootcheckReport& report)
{
    QStringList lines;
    if (!report.loaded) {
        lines << QStringLiteral("FOOTCHECK %1 — REFUSED: %2").arg(report.name, report.error);
        return lines.join(QLatin1Char('\n'));
    }
    QString verdict = report.accepted() ? QStringLiteral("ACCEPTED") : QStringLiteral("REFUSED");
    if (report.accepted() && report.notJudged() > 0) {
        verdict += QStringLiteral(" (%1 check(s) not judged)").arg(report.notJudged());
    }
    lines << QStringLiteral("FOOTCHECK %1 — %2 pad(s), %3 check(s): %4 passed, %5 failed, "
                            "%6 not judged — %7")
                 .arg(report.name)
                 .arg(report.pads)
                 .arg(int(report.checks.size()))
                 .arg(report.passed())
                 .arg(report.failed())
                 .arg(report.notJudged())
                 .arg(verdict);
    for (const FootcheckCheck& c : report.checks) {
        lines << QStringLiteral("  %1 %2 %3")
                     .arg(footcheckIdToken(c.id), -9)
                     .arg(footcheckVerdictToken(c.verdict), -4)
                     .arg(c.summary);
        for (const FootcheckFinding& f : c.findings)
            lines << QStringLiteral("      - %1").arg(f.detail);
    }
    return lines.join(QLatin1Char('\n'));
}

QString footcheckAggregateText(const std::vector<FootcheckReport>& reports)
{
    int accepted = 0;
    int refused = 0;
    int passed = 0;
    int failed = 0;
    int notJudged = 0;
    int failures = 0;
    for (const FootcheckReport& r : reports) {
        if (r.accepted())
            ++accepted;
        else
            ++refused;
        passed += r.passed();
        failed += r.failed();
        notJudged += r.notJudged();
        failures += r.failures();
    }
    const int checks = passed + failed + notJudged;
    return QStringLiteral("FOOTCHECK: %1 footprint(s) — %2 accepted, %3 REFUSED — %4 check(s): %5 "
                          "passed, %6 failed, %7 not judged, %8 failure(s)")
        .arg(int(reports.size()))
        .arg(accepted)
        .arg(refused)
        .arg(checks)
        .arg(passed)
        .arg(failed)
        .arg(notJudged)
        .arg(failures);
}

} // namespace pcb
} // namespace viki
