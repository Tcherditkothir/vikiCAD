#include "SymbolBridge.h"

#include <algorithm>
#include <cmath>

#include <QJsonArray>
#include <QJsonObject>
#include <QCryptographicHash>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/altium/SchLibIo.h"
#include "io/kicad/KicadSymIo.h"

// The neutral symbol picture (SymbolBridge.h) and the native block, both ways.
// Everything here is ordinary entities: no symbol-specific shape, no second
// geometry model — which is the invariant the whole library plan rests on.

namespace viki {
namespace io {
namespace {

constexpr double kPinWidthMm = 0.2; // a pin carries no width in either format
constexpr double kPolyEps = 1e-9;

QString coord(const Vec2d& p)
{
    return QStringLiteral("(%1,%2)").arg(p.x, 0, 'f', 3).arg(p.y, 0, 'f', 3);
}

void addStroke(BlockDef& block, const std::vector<Vec2d>& pts, bool closed, double width,
               quint32 color, const char* role)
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
    if (color != 0) {
        ColorSpec spec;
        spec.byLayer = false;
        spec.rgb = color & 0xFFFFFFu;
        poly->setColor(spec);
    }
    if (role)
        poly->setExtraValue(QStringLiteral("sch.role"), QString::fromLatin1(role));
    block.entities.push_back(std::move(poly));
}

} // namespace

const char* const kSymbolMetaKey = "symbol";

Vec2d NativePin::tip() const
{
    const double r = directionDeg * M_PI / 180.0;
    return Vec2d{location.x + std::cos(r) * lengthMm, location.y + std::sin(r) * lengthMm};
}

SymbolBridgeResult buildSymbolBlock(const NativeSymbol& sym, BlockDef& block)
{
    SymbolBridgeResult res;
    if (sym.name.isEmpty()) {
        res.error = QStringLiteral("the symbol has no name");
        return res;
    }
    block.name = sym.name;
    block.basePoint = Vec2d{0.0, 0.0};
    block.entities.clear();

    // -------------------------------------------------------------- drawing
    for (const NativeShape& sh : sym.shapes) {
        switch (sh.kind) {
        case NativeShape::Kind::Polyline:
        case NativeShape::Kind::Polygon:
            if (sh.filled && sh.kind == NativeShape::Kind::Polygon && sh.points.size() >= 3) {
                auto hatch = std::make_unique<HatchEntity>();
                hatch->rings.push_back(sh.points);
                hatch->pattern = QStringLiteral("SOLID");
                if (sh.fillColor != 0) {
                    ColorSpec spec;
                    spec.byLayer = false;
                    spec.rgb = sh.fillColor & 0xFFFFFFu;
                    hatch->setColor(spec);
                }
                hatch->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("body"));
                block.entities.push_back(std::move(hatch));
            }
            addStroke(block, sh.points, sh.kind == NativeShape::Kind::Polygon, sh.widthMm,
                      sh.color, "body");
            res.strokes++;
            break;
        case NativeShape::Kind::Arc: {
            const Vec2d c = sh.points.empty() ? Vec2d{} : sh.points[0];
            auto arc = std::make_unique<ArcEntity>(c, sh.radius, sh.startDeg * M_PI / 180.0,
                                                   sh.sweepDeg * M_PI / 180.0);
            if (sh.color != 0) {
                ColorSpec spec;
                spec.byLayer = false;
                spec.rgb = sh.color & 0xFFFFFFu;
                arc->setColor(spec);
            }
            arc->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("body"));
            block.entities.push_back(std::move(arc));
            res.strokes++;
            break;
        }
        case NativeShape::Kind::Circle: {
            const Vec2d c = sh.points.empty() ? Vec2d{} : sh.points[0];
            auto circle = std::make_unique<CircleEntity>(c, sh.radius);
            if (sh.color != 0) {
                ColorSpec spec;
                spec.byLayer = false;
                spec.rgb = sh.color & 0xFFFFFFu;
                circle->setColor(spec);
            }
            circle->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("body"));
            block.entities.push_back(std::move(circle));
            res.strokes++;
            break;
        }
        case NativeShape::Kind::Ellipse: {
            const Vec2d c = sh.points.empty() ? Vec2d{} : sh.points[0];
            const double rx = std::abs(sh.radius) < kPolyEps ? 1.0 : sh.radius;
            const double ry = std::abs(sh.radius2) < kPolyEps ? rx : sh.radius2;
            auto ell = std::make_unique<EllipseEntity>(c, Vec2d{rx, 0.0}, ry / rx,
                                                       sh.startDeg * M_PI / 180.0,
                                                       sh.endDeg * M_PI / 180.0);
            if (sh.color != 0) {
                ColorSpec spec;
                spec.byLayer = false;
                spec.rgb = sh.color & 0xFFFFFFu;
                ell->setColor(spec);
            }
            ell->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("body"));
            block.entities.push_back(std::move(ell));
            res.strokes++;
            break;
        }
        case NativeShape::Kind::Text: {
            if (sh.text.isEmpty())
                break;
            const Vec2d at = sh.points.empty() ? Vec2d{} : sh.points[0];
            auto t = std::make_unique<TextEntity>(at, sh.textHeightMm, 0.0, sh.text);
            if (sh.color != 0) {
                ColorSpec spec;
                spec.byLayer = false;
                spec.rgb = sh.color & 0xFFFFFFu;
                t->setColor(spec);
            }
            t->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("body"));
            block.entities.push_back(std::move(t));
            res.texts++;
            break;
        }
        }
    }

    // ------------------------------------------------------------ pin table
    for (const NativePin& p : sym.pins) {
        std::vector<PolyVertex> verts{PolyVertex{p.location, 0.0}, PolyVertex{p.tip(), 0.0}};
        auto line = std::make_unique<PolylineEntity>(std::move(verts), false);
        line->setWidth(kPinWidthMm);
        line->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
        line->setExtraValue(QStringLiteral("sch.pinnumber"), p.number);
        line->setExtraValue(QStringLiteral("sch.pinname"), p.name);
        line->setExtraValue(QStringLiteral("sch.elec"), sch::pinRoleName(p.role));
        line->setExtraValue(QStringLiteral("sch.pindir"), p.directionDeg);
        line->setExtraValue(QStringLiteral("sch.pinlen"), p.lengthMm);
        if (p.hidden)
            line->setExtraValue(QStringLiteral("sch.hidden"), true);
        if (!p.showName)
            line->setExtraValue(QStringLiteral("sch.showname"), false);
        if (!p.showDesignator)
            line->setExtraValue(QStringLiteral("sch.shownumber"), false);
        if (p.innerEdge != 0)
            line->setExtraValue(QStringLiteral("sch.pininner"), p.innerEdge);
        if (p.outerEdge != 0)
            line->setExtraValue(QStringLiteral("sch.pinouter"), p.outerEdge);
        if (p.inside != 0)
            line->setExtraValue(QStringLiteral("sch.pininside"), p.inside);
        if (p.outside != 0)
            line->setExtraValue(QStringLiteral("sch.pinoutside"), p.outside);
        block.entities.push_back(std::move(line));
        res.pins++;
    }

    // ------------------------------------------- attributes and the tag bag
    const auto attdef = [&block](const QString& tag, const QString& value, double y) {
        block.entities.push_back(std::make_unique<AttDefEntity>(Vec2d{-2.54, y}, 2.2, tag, value));
    };
    attdef(QStringLiteral("DESIGNATOR"),
           sym.designator.isEmpty() ? QStringLiteral("U?") : sym.designator, 2.5);
    attdef(QStringLiteral("VALUE"), sym.value.isEmpty() ? sym.name : sym.value, 0.0);
    attdef(QStringLiteral("FOOTPRINT"), sym.footprint, -2.5);

    QString prefix;
    for (const QChar c : sym.designator) {
        if (c.isLetter())
            prefix += c;
        else
            break;
    }
    QJsonObject meta;
    meta.insert(QStringLiteral("name"), sym.name);
    meta.insert(QStringLiteral("description"), sym.description);
    meta.insert(QStringLiteral("prefix"),
                prefix.isEmpty() ? QStringLiteral("U") : prefix.toUpper());
    meta.insert(QStringLiteral("value"), sym.value);
    meta.insert(QStringLiteral("footprint"), sym.footprint);
    if (!sym.model3d.isEmpty())
        meta.insert(QStringLiteral("model3d"), sym.model3d);
    meta.insert(QStringLiteral("pins"), int(sym.pins.size()));
    meta.insert(QStringLiteral("partCount"), std::max(1, sym.partCount));
    block.meta.insert(QString::fromLatin1(kSymbolMetaKey), meta);

    // Anything the source had to approximate is carried out, never dropped.
    for (const QString& n : sym.notes)
        res.notes << n;
    res.ok = true;
    return res;
}

SymbolBridgeResult symbolFromBlock(const BlockDef& block, NativeSymbol& out)
{
    SymbolBridgeResult res;
    out = NativeSymbol{};
    out.name = block.name;
    out.partCount = 1;

    const QJsonObject meta = block.meta.value(QString::fromLatin1(kSymbolMetaKey)).toObject();
    out.description = meta.value(QStringLiteral("description")).toString();
    out.footprint = meta.value(QStringLiteral("footprint")).toString();
    out.model3d = meta.value(QStringLiteral("model3d")).toString();
    out.value = meta.value(QStringLiteral("value")).toString();
    if (meta.contains(QStringLiteral("partCount")))
        out.partCount = std::max(1, meta.value(QStringLiteral("partCount")).toInt());

    for (const auto& e : block.entities) {
        if (const auto* ad = dynamic_cast<const AttDefEntity*>(e.get())) {
            if (ad->tag().compare(QLatin1String("DESIGNATOR"), Qt::CaseInsensitive) == 0)
                out.designator = ad->defaultValue();
            else if (ad->tag().compare(QLatin1String("VALUE"), Qt::CaseInsensitive) == 0)
                if (out.value.isEmpty())
                    out.value = ad->defaultValue();
            else if (ad->tag().compare(QLatin1String("FOOTPRINT"), Qt::CaseInsensitive) == 0
                     && out.footprint.isEmpty())
                out.footprint = ad->defaultValue();
            continue;
        }
        if (const auto* poly = dynamic_cast<const PolylineEntity*>(e.get())) {
            const QJsonObject& x = e->extra();
            if (x.value(QStringLiteral("sch.role")).toString() == QLatin1String("pin")) {
                NativePin pin;
                pin.number = x.value(QStringLiteral("sch.pinnumber")).toString();
                pin.name = x.value(QStringLiteral("sch.pinname")).toString();
                if (!sch::pinRoleFromName(x.value(QStringLiteral("sch.elec")).toString(), &pin.role))
                    pin.role = sch::PinRole::Passive;
                if (poly->vertices().size() < 2)
                    continue;
                pin.location = poly->vertices().front().pos;
                const Vec2d tip = poly->vertices().back().pos;
                const QJsonValue dir = x.value(QStringLiteral("sch.pindir"));
                const QJsonValue len = x.value(QStringLiteral("sch.pinlen"));
                if (dir.isDouble())
                    pin.directionDeg = dir.toDouble();
                else
                    pin.directionDeg = std::atan2(tip.y - pin.location.y, tip.x - pin.location.x)
                                       * 180.0 / M_PI;
                if (len.isDouble())
                    pin.lengthMm = len.toDouble();
                else
                    pin.lengthMm = std::hypot(tip.x - pin.location.x, tip.y - pin.location.y);
                pin.hidden = x.value(QStringLiteral("sch.hidden")).toBool();
                pin.showName = x.value(QStringLiteral("sch.showname")).toBool(true);
                pin.showDesignator = x.value(QStringLiteral("sch.shownumber")).toBool(true);
                pin.innerEdge = x.value(QStringLiteral("sch.pininner")).toInt();
                pin.outerEdge = x.value(QStringLiteral("sch.pinouter")).toInt();
                pin.inside = x.value(QStringLiteral("sch.pininside")).toInt();
                pin.outside = x.value(QStringLiteral("sch.pinoutside")).toInt();
                out.pins.push_back(std::move(pin));
                continue;
            }
            NativeShape sh;
            sh.kind = poly->isClosed() ? NativeShape::Kind::Polygon : NativeShape::Kind::Polyline;
            for (const PolyVertex& v : poly->vertices())
                sh.points.push_back(v.pos);
            sh.widthMm = poly->width();
            const ColorSpec c = poly->color();
            sh.color = c.byLayer ? 0u : (c.rgb & 0xFFFFFFu);
            out.shapes.push_back(std::move(sh));
            continue;
        }
        if (const auto* arc = dynamic_cast<const ArcEntity*>(e.get())) {
            NativeShape sh;
            sh.kind = NativeShape::Kind::Arc;
            sh.points = {arc->center()};
            sh.radius = arc->radius();
            sh.startDeg = arc->startAngle() * 180.0 / M_PI;
            sh.sweepDeg = arc->sweep() * 180.0 / M_PI;
            out.shapes.push_back(std::move(sh));
            continue;
        }
        if (const auto* circle = dynamic_cast<const CircleEntity*>(e.get())) {
            NativeShape sh;
            sh.kind = NativeShape::Kind::Circle;
            sh.points = {circle->center()};
            sh.radius = circle->radius();
            out.shapes.push_back(std::move(sh));
            continue;
        }
        if (const auto* ell = dynamic_cast<const EllipseEntity*>(e.get())) {
            NativeShape sh;
            sh.kind = NativeShape::Kind::Ellipse;
            sh.points = {ell->center()};
            sh.radius = ell->majorAxis().length();
            sh.radius2 = sh.radius * ell->ratio();
            sh.startDeg = ell->startParam() * 180.0 / M_PI;
            sh.endDeg = ell->endParam() * 180.0 / M_PI;
            out.shapes.push_back(std::move(sh));
            continue;
        }
        if (const auto* t = dynamic_cast<const TextEntity*>(e.get())) {
            NativeShape sh;
            sh.kind = NativeShape::Kind::Text;
            sh.points = {t->position()};
            sh.text = t->text();
            sh.textHeightMm = t->height();
            // A text has no stroke width in either format; the default 0.2 of
            // the other shapes would be an invention that the round trip then
            // reports as a difference.
            sh.widthMm = 0.0;
            out.shapes.push_back(std::move(sh));
            continue;
        }
        if (const auto* hatch = dynamic_cast<const HatchEntity*>(e.get())) {
            if (hatch->rings.empty())
                continue;
            NativeShape sh;
            sh.kind = NativeShape::Kind::Polygon;
            sh.points = hatch->rings.front();
            sh.filled = true;
            const ColorSpec c = hatch->color();
            sh.fillColor = c.byLayer ? 0u : (c.rgb & 0xFFFFFFu);
            out.shapes.push_back(std::move(sh));
            continue;
        }
    }

    if (out.designator.isEmpty()) {
        // A block that carries no DESIGNATOR AttDef still has a prefix in its
        // tag bag; a symbol needs a designator to be exported, so state one.
        const QString prefix = meta.value(QStringLiteral("prefix")).toString(QStringLiteral("U"));
        out.designator = prefix + QStringLiteral("?");
        res.notes << QStringLiteral("block '%1' states no DESIGNATOR AttDef — exported as '%2'")
                         .arg(block.name, out.designator);
    }
    if (out.value.isEmpty())
        out.value = out.name;
    res.ok = true;
    res.pins = int(out.pins.size());
    res.strokes = int(out.shapes.size());
    return res;
}

QString symbolFileStem(const QString& name)
{
    QString stem;
    for (const QChar c : name) {
        if (c.isLetterOrNumber() || c == QLatin1Char('-') || c == QLatin1Char('_')
            || c == QLatin1Char('.'))
            stem += c;
        else
            stem += QLatin1Char('_');
    }
    if (stem.isEmpty())
        stem = QStringLiteral("symbol");
    return stem;
}

QString nativePinTableDigest(const std::vector<io::NativePin>& pins)
{
    QStringList lines;
    for (const NativePin& p : pins) {
        const double deg = std::round(p.directionDeg * 1000.0) / 1000.0;
        lines << QStringLiteral("%1|%2|%3|%4|%5,%6|%7")
                     .arg(p.number, p.name, sch::pinRoleName(p.role))
                     .arg(deg, 0, 'f', 3)
                     .arg(std::round(p.location.x * 1e6) / 1e6, 0, 'f', 6)
                     .arg(std::round(p.location.y * 1e6) / 1e6, 0, 'f', 6)
                     .arg(std::round(p.lengthMm * 1e6) / 1e6, 0, 'f', 6);
    }
    lines.sort();
    return QString::fromLatin1(
        QCryptographicHash::hash(lines.join(QLatin1Char('\n')).toUtf8(), QCryptographicHash::Sha256)
            .toHex());
}

// ---------------------------------------------------------------- adapters
namespace {

double normalizeDeg(double d)
{
    double r = std::fmod(d, 360.0);
    if (r < 0.0)
        r += 360.0;
    return r;
}

sch::PinRole roleFromElec(altium::PinElec e)
{
    // The two vocabularies are the same eight values, in the same order — that
    // is not a coincidence, it is why the enum was not invented twice.
    switch (e) {
    case altium::PinElec::Input: return sch::PinRole::Input;
    case altium::PinElec::InputOutput: return sch::PinRole::Bidir;
    case altium::PinElec::Output: return sch::PinRole::Output;
    case altium::PinElec::OpenCollector: return sch::PinRole::OpenCollector;
    case altium::PinElec::Passive: return sch::PinRole::Passive;
    case altium::PinElec::HiZ: return sch::PinRole::TriState;
    case altium::PinElec::OpenEmitter: return sch::PinRole::OpenEmitter;
    case altium::PinElec::Power: return sch::PinRole::Power;
    }
    return sch::PinRole::Passive;
}

altium::PinElec elecFromRole(sch::PinRole r)
{
    switch (r) {
    case sch::PinRole::Input: return altium::PinElec::Input;
    case sch::PinRole::Bidir: return altium::PinElec::InputOutput;
    case sch::PinRole::Output: return altium::PinElec::Output;
    case sch::PinRole::OpenCollector: return altium::PinElec::OpenCollector;
    case sch::PinRole::Passive: return altium::PinElec::Passive;
    case sch::PinRole::TriState: return altium::PinElec::HiZ;
    case sch::PinRole::OpenEmitter: return altium::PinElec::OpenEmitter;
    case sch::PinRole::Power: return altium::PinElec::Power;
    }
    return altium::PinElec::Passive;
}

sch::PinRole roleFromKicad(const QString& type, QStringList* notes, const QString& symbol)
{
    const QString t = type.trimmed().toLower();
    if (t == QLatin1String("input") || t.isEmpty())
        return sch::PinRole::Input;
    if (t == QLatin1String("output"))
        return sch::PinRole::Output;
    if (t == QLatin1String("bidirectional"))
        return sch::PinRole::Bidir;
    if (t == QLatin1String("tri_state"))
        return sch::PinRole::TriState;
    if (t == QLatin1String("passive"))
        return sch::PinRole::Passive;
    if (t == QLatin1String("power_in") || t == QLatin1String("power_out"))
        return sch::PinRole::Power;
    if (t == QLatin1String("open_collector"))
        return sch::PinRole::OpenCollector;
    if (t == QLatin1String("open_emitter"))
        return sch::PinRole::OpenEmitter;
    // `free`, `unspecified`, `no_connect`: no native counterpart. Passive is the
    // honest floor, and the loss is NAMED with the pin it happened to.
    if (notes)
        *notes << QStringLiteral("%1: pin type '%2' has no native counterpart — kept as passive")
                      .arg(symbol, t);
    return sch::PinRole::Passive;
}

QString kicadTypeFromRole(sch::PinRole r)
{
    switch (r) {
    case sch::PinRole::Input: return QStringLiteral("input");
    case sch::PinRole::Output: return QStringLiteral("output");
    case sch::PinRole::Bidir: return QStringLiteral("bidirectional");
    case sch::PinRole::TriState: return QStringLiteral("tri_state");
    case sch::PinRole::Passive: return QStringLiteral("passive");
    case sch::PinRole::Power: return QStringLiteral("power_in");
    case sch::PinRole::OpenCollector: return QStringLiteral("open_collector");
    case sch::PinRole::OpenEmitter: return QStringLiteral("open_emitter");
    }
    return QStringLiteral("passive");
}

// The four corners of an Altium rectangle, counter-clockwise from the low one.
std::vector<Vec2d> rectCorners(const Vec2d& a, const Vec2d& b)
{
    const double x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x);
    const double y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
    return {Vec2d{x0, y0}, Vec2d{x1, y0}, Vec2d{x1, y1}, Vec2d{x0, y1}};
}

// A rounded rectangle with no native entity: six segments per corner, the same
// approximation io/SchDocIo.cpp uses for the same record.
std::vector<Vec2d> roundRectCorners(const Vec2d& a, const Vec2d& b, double radius)
{
    const double x0 = std::min(a.x, b.x), x1 = std::max(a.x, b.x);
    const double y0 = std::min(a.y, b.y), y1 = std::max(a.y, b.y);
    if (radius <= 0.0)
        return rectCorners(a, b);
    const double rx = std::min(radius, (x1 - x0) * 0.5);
    const double ry = std::min(radius, (y1 - y0) * 0.5);
    const Vec2d centres[4] = {{x1 - rx, y0 + ry}, {x1 - rx, y1 - ry},
                              {x0 + rx, y1 - ry}, {x0 + rx, y0 + ry}};
    const double base[4] = {-M_PI / 2, 0.0, M_PI / 2, M_PI};
    std::vector<Vec2d> pts;
    for (int corner = 0; corner < 4; ++corner)
        for (int k = 0; k <= 6; ++k) {
            const double t = base[corner] + (M_PI / 2) * double(k) / 6.0;
            pts.push_back(Vec2d{centres[corner].x + rx * std::cos(t),
                                centres[corner].y + ry * std::sin(t)});
        }
    return pts;
}

// A pie (centre + radius + two angles) has no native entity: the outline plus
// the two radii, sampled.
std::vector<Vec2d> pieOutline(const Vec2d& c, double radius, double startDeg, double endDeg)
{
    double sweep = normalizeDeg(endDeg - startDeg);
    if (sweep <= 0.0)
        sweep += 360.0;
    std::vector<Vec2d> pts;
    pts.push_back(c);
    const int steps = 24;
    for (int k = 0; k <= steps; ++k) {
        const double t = (startDeg + sweep * double(k) / steps) * M_PI / 180.0;
        pts.push_back(Vec2d{c.x + radius * std::cos(t), c.y + radius * std::sin(t)});
    }
    return pts;
}

// Three points → centre, radius, start angle and sweep (CCW positive), which is
// what both the native ArcEntity and the Altium arc record state.
bool arcFromThreePoints(const Vec2d& a, const Vec2d& m, const Vec2d& b, Vec2d& centre,
                        double& radius, double& startDeg, double& sweepDeg)
{
    const double ax = a.x, ay = a.y, bx = m.x, by = m.y, cx = b.x, cy = b.y;
    const double d = 2.0 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
    if (std::abs(d) < 1e-12)
        return false; // collinear: no arc
    const double a2 = ax * ax + ay * ay;
    const double b2 = bx * bx + by * by;
    const double c2 = cx * cx + cy * cy;
    centre = Vec2d{(a2 * (by - cy) + b2 * (cy - ay) + c2 * (ay - by)) / d,
                   (a2 * (cx - bx) + b2 * (ax - cx) + c2 * (bx - ax)) / d};
    radius = (a - centre).length();
    startDeg = std::atan2(a.y - centre.y, a.x - centre.x) * 180.0 / M_PI;
    const double midDeg = std::atan2(m.y - centre.y, m.x - centre.x) * 180.0 / M_PI;
    const double endDeg = std::atan2(b.y - centre.y, b.x - centre.x) * 180.0 / M_PI;
    double sweep = normalizeDeg(endDeg - startDeg);
    if (sweep <= 0.0)
        sweep += 360.0;
    const double toMid = normalizeDeg(midDeg - startDeg);
    if (toMid > sweep)
        sweep -= 360.0; // the middle point is not on the counter-clockwise path
    startDeg = normalizeDeg(startDeg);
    sweepDeg = sweep;
    return true;
}

} // namespace

NativeSymbol nativeFromSchLib(const altium::SchLibSymbol& s)
{
    NativeSymbol out;
    out.name = s.name;
    out.description = s.description;
    out.designator = s.designator;
    out.value = s.value.isEmpty() ? s.comment : s.value;
    out.footprint = s.footprint;
    out.model3d = s.model3d;
    out.partCount = std::max(1, s.partCount);

    for (const altium::SchLibPin& p : s.pins) {
        NativePin pin;
        pin.number = p.designator;
        pin.name = p.name;
        pin.role = roleFromElec(p.elec);
        pin.location = p.location;
        pin.directionDeg = normalizeDeg(double(p.orientation & 3) * 90.0);
        pin.lengthMm = p.lengthMm;
        pin.hidden = p.hidden;
        pin.showName = p.showName;
        pin.showDesignator = p.showDesignator;
        pin.innerEdge = p.symbolInnerEdge;
        pin.outerEdge = p.symbolOuterEdge;
        pin.inside = p.symbolInside;
        pin.outside = p.symbolOutside;
        out.pins.push_back(std::move(pin));
    }

    for (const altium::SchLibShape& sh : s.shapes) {
        NativeShape n;
        n.widthMm = sh.width > 0.0 ? sh.width : 0.1016;
        n.color = sh.color & 0xFFFFFFu;
        n.filled = sh.solid;
        n.fillColor = sh.areaColor & 0xFFFFFFu;
        switch (sh.kind) {
        case altium::ShapeKind::Line:
            n.kind = NativeShape::Kind::Polyline;
            n.points = sh.points;
            break;
        case altium::ShapeKind::Rect:
            n.kind = NativeShape::Kind::Polygon;
            n.points = sh.points.size() >= 2 ? rectCorners(sh.points[0], sh.points[1])
                                             : sh.points;
            break;
        case altium::ShapeKind::Polyline:
            n.kind = NativeShape::Kind::Polyline;
            n.points = sh.points;
            break;
        case altium::ShapeKind::Polygon:
            n.kind = NativeShape::Kind::Polygon;
            n.points = sh.points;
            break;
        case altium::ShapeKind::Arc: {
            n.kind = NativeShape::Kind::Arc;
            n.points = sh.points;
            n.radius = sh.radius;
            n.startDeg = normalizeDeg(sh.startAngle);
            double sweep = normalizeDeg(sh.endAngle - sh.startAngle);
            if (sweep <= 0.0)
                sweep += 360.0;
            n.sweepDeg = sweep;
            break;
        }
        case altium::ShapeKind::Ellipse:
            n.kind = NativeShape::Kind::Ellipse;
            n.points = sh.points;
            n.radius = sh.radius;
            n.radius2 = sh.radius2 > 0.0 ? sh.radius2 : sh.radius;
            n.startDeg = 0.0;
            n.endDeg = 360.0;
            break;
        case altium::ShapeKind::EllipticalArc:
            n.kind = NativeShape::Kind::Ellipse;
            n.points = sh.points;
            n.radius = sh.radius;
            n.radius2 = sh.radius2 > 0.0 ? sh.radius2 : sh.radius;
            n.startDeg = normalizeDeg(sh.startAngle);
            n.endDeg = normalizeDeg(sh.endAngle);
            if (n.endDeg <= n.startDeg)
                n.endDeg += 360.0;
            break;
        case altium::ShapeKind::Pie:
            n.kind = NativeShape::Kind::Polygon;
            n.points = sh.points.empty()
                           ? sh.points
                           : pieOutline(sh.points[0], sh.radius, sh.startAngle, sh.endAngle);
            out.notes << QStringLiteral("%1: pie %2°..%3° sampled as a polygon (no native entity)")
                             .arg(s.name)
                             .arg(sh.startAngle, 0, 'f', 1)
                             .arg(sh.endAngle, 0, 'f', 1);
            break;
        case altium::ShapeKind::RoundRect:
            n.kind = NativeShape::Kind::Polygon;
            if (sh.points.size() >= 2)
                n.points = roundRectCorners(sh.points[0], sh.points[1], sh.cornerRadius);
            if (sh.cornerRadius > 0.0)
                out.notes << QStringLiteral("%1: rounded rectangle sampled as a polygon (no "
                                            "native entity)")
                                 .arg(s.name);
            break;
        case altium::ShapeKind::Bezier: {
            n.kind = NativeShape::Kind::Polyline;
            if (sh.points.size() >= 4) {
                const int steps = 24;
                for (int k = 0; k <= steps; ++k) {
                    const double t = double(k) / steps, u = 1.0 - t;
                    const double b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t,
                                 b3 = t * t * t;
                    n.points.push_back(Vec2d{b0 * sh.points[0].x + b1 * sh.points[1].x
                                                 + b2 * sh.points[2].x + b3 * sh.points[3].x,
                                             b0 * sh.points[0].y + b1 * sh.points[1].y
                                                 + b2 * sh.points[2].y + b3 * sh.points[3].y});
                }
            }
            out.notes << QStringLiteral("%1: Bézier sampled into %2 segments").arg(s.name)
                             .arg(n.points.size());
            break;
        }
        case altium::ShapeKind::Text:
            n.kind = NativeShape::Kind::Text;
            n.points = sh.points;
            n.text = sh.text;
            n.textHeightMm = sh.textHeight;
            break;
        }
        out.shapes.push_back(std::move(n));
    }
    return out;
}

altium::SchLibSymbol schLibFromNative(const NativeSymbol& s)
{
    altium::SchLibSymbol out;
    out.name = s.name;
    out.description = s.description;
    out.designator = s.designator;
    out.value = s.value;
    out.comment = s.value;
    out.footprint = s.footprint;
    out.model3d = s.model3d;
    out.partCount = std::max(1, s.partCount);

    for (const NativePin& p : s.pins) {
        altium::SchLibPin pin;
        pin.designator = p.number;
        pin.name = p.name;
        pin.elec = elecFromRole(p.role);
        pin.orientation = int(std::lround(normalizeDeg(p.directionDeg) / 90.0)) & 3;
        pin.location = p.location;
        pin.lengthMm = p.lengthMm;
        pin.hidden = p.hidden;
        pin.showName = p.showName;
        pin.showDesignator = p.showDesignator;
        pin.symbolInnerEdge = p.innerEdge;
        pin.symbolOuterEdge = p.outerEdge;
        pin.symbolInside = p.inside;
        pin.symbolOutside = p.outside;
        out.pins.push_back(std::move(pin));
    }

    for (const NativeShape& n : s.shapes) {
        altium::SchLibShape sh;
        sh.width = n.widthMm;
        sh.lineWidthCode = n.widthMm >= 1.016 ? 3 : n.widthMm >= 0.508 ? 2
                            : n.widthMm >= 0.254 ? 1
                                                 : 0;
        sh.color = n.color;
        sh.solid = n.filled;
        sh.areaColor = n.fillColor;
        switch (n.kind) {
        case NativeShape::Kind::Polyline:
            sh.kind = altium::ShapeKind::Polyline;
            sh.points = n.points;
            break;
        case NativeShape::Kind::Polygon: {
            sh.kind = altium::ShapeKind::Polygon;
            sh.points = n.points;
            // A closed rectangle drawn as a 4-vertex polygon becomes a
            // RECTANGLE again: the record kind is what the format's round trip
            // compares, and Altium draws the same box.
            if (n.points.size() == 5
                && (n.points.front() - n.points.back()).length() < 1e-9) {
                const std::vector<Vec2d> c(n.points.begin(), n.points.end() - 1);
                const double x0 = c[0].x, y0 = c[0].y;
                bool axis = true;
                for (size_t k = 0; k < c.size() && axis; ++k) {
                    const Vec2d& p = c[k];
                    axis = (std::abs(p.x - x0) < 1e-9 || std::abs(p.y - y0) < 1e-9);
                }
                if (axis) {
                    double x1 = x0, y1 = y0;
                    for (const Vec2d& p : c) {
                        x1 = std::max(x1, p.x);
                        y1 = std::max(y1, p.y);
                    }
                    sh.kind = altium::ShapeKind::Rect;
                    sh.points = {Vec2d{x0, y0}, Vec2d{x1, y1}};
                }
            }
            break;
        }
        case NativeShape::Kind::Arc:
            sh.kind = altium::ShapeKind::Arc;
            sh.points = n.points;
            sh.radius = n.radius;
            sh.startAngle = normalizeDeg(n.startDeg);
            sh.endAngle = normalizeDeg(n.startDeg + n.sweepDeg);
            break;
        case NativeShape::Kind::Circle:
            sh.kind = altium::ShapeKind::Ellipse;
            sh.points = n.points;
            sh.radius = n.radius;
            sh.radius2 = n.radius;
            break;
        case NativeShape::Kind::Ellipse:
            sh.kind = (std::abs(normalizeDeg(n.endDeg - n.startDeg) - 360.0) < 1e-6)
                          ? altium::ShapeKind::Ellipse
                          : altium::ShapeKind::EllipticalArc;
            sh.points = n.points;
            sh.radius = n.radius;
            sh.radius2 = n.radius2;
            sh.startAngle = n.startDeg;
            sh.endAngle = n.endDeg;
            break;
        case NativeShape::Kind::Text:
            sh.kind = altium::ShapeKind::Text;
            sh.points = n.points;
            sh.text = n.text;
            // An Altium text states only a FONTID; the size lives in the
            // library's font table, so the height is snapped to what an integer
            // SIZE_n can state (see the writer's table builder) and the change
            // is NAMED rather than left to the digest to discover.
            sh.width = 0.0;
            sh.lineWidthCode = 0;
            sh.textHeight = n.textHeightMm;
            break;
        }
        out.shapes.push_back(std::move(sh));
    }
    return out;
}

NativeSymbol nativeFromKicadSym(const KicadSymSymbol& s)
{
    NativeSymbol out;
    out.name = s.name;
    for (const KicadSymProperty& p : s.properties) {
        if (p.name.compare(QLatin1String("Reference"), Qt::CaseInsensitive) == 0)
            out.designator = p.value;
        else if (p.name.compare(QLatin1String("Value"), Qt::CaseInsensitive) == 0)
            out.value = p.value;
        else if (p.name.compare(QLatin1String("Footprint"), Qt::CaseInsensitive) == 0)
            out.footprint = p.value;
        else if (p.name.compare(QLatin1String("Description"), Qt::CaseInsensitive) == 0
                 || p.name.compare(QLatin1String("ki_description"), Qt::CaseInsensitive) == 0)
            out.description = p.value;
        else if (p.name.compare(QLatin1String("ki_keywords"), Qt::CaseInsensitive) == 0)
            out.notes << QStringLiteral("%1: keywords '%2' not modelled (native symbols carry "
                                        "tags in their index)")
                             .arg(s.name, p.value);
    }
    for (const KicadSymPin& p : s.pins) {
        NativePin pin;
        pin.number = p.number;
        pin.name = p.name;
        pin.role = roleFromKicad(p.type, &out.notes, s.name);
        // KiCad's `at` is the ELECTRICAL end and `angle` points INTO the body.
        const double rad = p.angleDeg * M_PI / 180.0;
        pin.location = Vec2d{p.at.x + std::cos(rad) * p.lengthMm,
                             p.at.y + std::sin(rad) * p.lengthMm};
        pin.directionDeg = normalizeDeg(p.angleDeg + 180.0);
        pin.lengthMm = p.lengthMm;
        pin.hidden = p.hidden;
        pin.showName = !s.hidePinNames;
        pin.showDesignator = !s.hidePinNumbers;
        out.pins.push_back(std::move(pin));
    }
    for (const KicadSymShape& sh : s.shapes) {
        NativeShape n;
        n.widthMm = sh.widthMm > 0.0 ? sh.widthMm : 0.1016;
        n.filled = sh.fillType == QLatin1String("background")
                   || sh.fillType == QLatin1String("outline");
        switch (sh.kind) {
        case KicadSymShape::Kind::Rect:
            n.kind = NativeShape::Kind::Polygon;
            if (sh.points.size() >= 2)
                n.points = rectCorners(sh.points[0], sh.points[1]);
            break;
        case KicadSymShape::Kind::Polyline:
            n.kind = NativeShape::Kind::Polyline;
            n.points = sh.points;
            break;
        case KicadSymShape::Kind::Circle:
            n.kind = NativeShape::Kind::Circle;
            n.points = sh.points;
            n.radius = sh.radius;
            break;
        case KicadSymShape::Kind::Arc: {
            if (sh.points.size() < 3)
                break;
            Vec2d centre;
            double radius = 0.0, start = 0.0, sweep = 0.0;
            if (!arcFromThreePoints(sh.points[0], sh.points[1], sh.points[2], centre, radius,
                                    start, sweep)) {
                n.kind = NativeShape::Kind::Polyline;
                n.points = sh.points;
                out.notes << QStringLiteral("%1: a collinear 3-point arc kept as a polyline")
                                 .arg(s.name);
                break;
            }
            n.kind = NativeShape::Kind::Arc;
            n.points = {centre};
            n.radius = radius;
            n.startDeg = start;
            n.sweepDeg = sweep;
            break;
        }
        case KicadSymShape::Kind::Text:
            n.kind = NativeShape::Kind::Text;
            n.points = sh.points;
            n.text = sh.text;
            n.textHeightMm = sh.textHeightMm;
            break;
        }
        out.shapes.push_back(std::move(n));
    }
    if (out.designator.isEmpty())
        out.designator = QStringLiteral("U?");
    if (out.value.isEmpty())
        out.value = s.name;
    if (s.units > 1)
        out.notes << QStringLiteral("%1: %2 units — all units read into one block; the native "
                                    "model has no per-unit split yet")
                         .arg(s.name)
                         .arg(s.units);
    return out;
}

KicadSymSymbol kicadSymFromNative(const NativeSymbol& s)
{
    KicadSymSymbol out;
    out.name = s.name;
    const auto prop = [&out](const char* name, const QString& value, bool hidden) {
        KicadSymProperty p;
        p.name = QString::fromLatin1(name);
        p.value = value;
        p.hidden = hidden;
        out.properties.push_back(std::move(p));
    };
    prop("Reference", s.designator.isEmpty() ? QStringLiteral("U?") : s.designator, false);
    prop("Value", s.value.isEmpty() ? s.name : s.value, false);
    prop("Footprint", s.footprint, true);
    prop("Datasheet", QString(), true);
    if (!s.description.isEmpty())
        prop("Description", s.description, true);
    out.hidePinNames = std::any_of(s.pins.begin(), s.pins.end(),
                                   [](const NativePin& p) { return !p.showName; })
                       && std::all_of(s.pins.begin(), s.pins.end(),
                                      [](const NativePin& p) { return !p.showName; });
    out.hidePinNumbers = std::all_of(s.pins.begin(), s.pins.end(),
                                     [](const NativePin& p) { return !p.showDesignator; });

    for (const NativePin& p : s.pins) {
        KicadSymPin pin;
        pin.number = p.number;
        pin.name = p.name;
        pin.type = kicadTypeFromRole(p.role);
        pin.style = QStringLiteral("line");
        pin.at = p.tip();
        pin.angleDeg = normalizeDeg(p.directionDeg + 180.0);
        pin.lengthMm = p.lengthMm;
        pin.hidden = p.hidden;
        out.pins.push_back(std::move(pin));
    }
    for (const NativeShape& n : s.shapes) {
        KicadSymShape sh;
        sh.widthMm = n.widthMm;
        sh.fillType = n.filled ? QStringLiteral("background") : QStringLiteral("none");
        switch (n.kind) {
        case NativeShape::Kind::Polyline:
            sh.kind = KicadSymShape::Kind::Polyline;
            sh.points = n.points;
            break;
        case NativeShape::Kind::Polygon: {
            sh.kind = KicadSymShape::Kind::Polyline;
            sh.points = n.points;
            if (!sh.points.empty())
                sh.points.push_back(sh.points.front()); // KiCad closes by repetition
            break;
        }
        case NativeShape::Kind::Arc: {
            sh.kind = KicadSymShape::Kind::Arc;
            const Vec2d c = n.points.empty() ? Vec2d{} : n.points[0];
            const auto at = [&c, &n](double deg) {
                const double r = deg * M_PI / 180.0;
                return Vec2d{c.x + n.radius * std::cos(r), c.y + n.radius * std::sin(r)};
            };
            sh.points = {at(n.startDeg), at(n.startDeg + n.sweepDeg * 0.5),
                         at(n.startDeg + n.sweepDeg)};
            break;
        }
        case NativeShape::Kind::Circle:
            sh.kind = KicadSymShape::Kind::Circle;
            sh.points = n.points;
            sh.radius = n.radius;
            break;
        case NativeShape::Kind::Ellipse: {
            // No ellipse in the KiCad symbol grammar: a full ellipse becomes a
            // circle when its radii are equal and a sampled polyline otherwise.
            const double rx = n.radius, ry = n.radius2 <= 0.0 ? n.radius : n.radius2;
            if (std::abs(rx - ry) < 1e-9 && std::abs(n.startDeg) < 1e-9
                && std::abs(std::abs(n.endDeg - n.startDeg) - 360.0) < 1e-6) {
                sh.kind = KicadSymShape::Kind::Circle;
                sh.points = n.points;
                sh.radius = rx;
            } else {
                sh.kind = KicadSymShape::Kind::Polyline;
                const Vec2d c = n.points.empty() ? Vec2d{} : n.points[0];
                const int steps = 48;
                for (int k = 0; k <= steps; ++k) {
                    const double t = (n.startDeg + (n.endDeg - n.startDeg) * double(k) / steps)
                                     * M_PI / 180.0;
                    sh.points.push_back(Vec2d{c.x + rx * std::cos(t), c.y + ry * std::sin(t)});
                }
            }
            break;
        }
        case NativeShape::Kind::Text:
            sh.kind = KicadSymShape::Kind::Text;
            sh.points = n.points;
            sh.text = n.text;
            sh.textHeightMm = n.textHeightMm;
            sh.widthMm = 0.0; // the symbol grammar states no stroke for a text
            break;
        }
        out.shapes.push_back(std::move(sh));
    }
    return out;
}

} // namespace io
} // namespace viki
