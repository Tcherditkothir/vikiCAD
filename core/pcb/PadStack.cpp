#include "pcb/PadStack.h"

#include <algorithm>
#include <cmath>

#include <QJsonValue>

#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/LayerTable.h"

namespace viki {
namespace pcb {

const char* const kExtraKey = "pcb.padstack";

namespace {

// Ten nanometres: the file's own quantum is 2.54e-5 mm, so anything below this
// is the same number written twice. Used to decide "the two sides are equal"
// without letting float noise write a table that says nothing.
constexpr double kSame = 1e-8;

} // namespace

QString padShapeToken(PadShape s)
{
    switch (s) {
    case PadShape::Circle: return QStringLiteral("circle");
    case PadShape::Rect: return QStringLiteral("rect");
    case PadShape::Octagon: return QStringLiteral("octagon");
    case PadShape::Oval: return QStringLiteral("oval");
    }
    return QStringLiteral("circle");
}

bool padShapeFromToken(const QString& t, PadShape& out)
{
    const QString k = t.trimmed().toLower();
    if (k == QLatin1String("circle") || k == QLatin1String("round")) {
        out = PadShape::Circle;
        return true;
    }
    if (k == QLatin1String("rect") || k == QLatin1String("rectangle")) {
        out = PadShape::Rect;
        return true;
    }
    if (k == QLatin1String("octagon") || k == QLatin1String("octagonal")) {
        out = PadShape::Octagon;
        return true;
    }
    if (k == QLatin1String("oval") || k == QLatin1String("stadium")) {
        out = PadShape::Oval;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- geometry
//
// The formulas are the reader's, digit for digit (they were extracted from
// Reader::addPad so that there is ONE answer to "what does this pad look like
// at this size"). A pad drawn before M9 and the same pad measured on a layer
// after it are therefore the same outline, not two approximations of it.
PadGeometry padGeometry(const Vec2d& centre, const PadSize& size, double rotationRad,
                        PadShape shape)
{
    PadGeometry g;
    g.centre = centre;

    const double w = size.w, h = size.h;
    const bool round = std::abs(w - h) < kSame;
    if (round && shape != PadShape::Rect) {
        g.circle = true;
        g.radius = std::max(w, h) / 2.0;
        return g;
    }

    const double hx = w / 2.0;
    const double hy = h / 2.0;
    const double cs = std::cos(rotationRad), sn = std::sin(rotationRad);
    const auto push = [&](std::vector<Vec2d>& pts, double x, double y) {
        pts.push_back(Vec2d{centre.x + x * cs - y * sn, centre.y + x * sn + y * cs});
    };

    if (shape == PadShape::Circle || shape == PadShape::Oval) {
        // A stadium around the long axis: sixteen segments per cap, each cap
        // bulging OUTWARD from its end of the core segment, so the outline
        // reaches +/- the full side on both axes.
        const bool alongX = w >= h;
        const double r = alongX ? hy : hx;          // half the SHORT side
        const double half = (alongX ? hx : hy) - r; // half the core segment
        constexpr int kSegments = 16;
        for (int i = 0; i <= kSegments; ++i) { // far cap, -90..+90 around (+half,0)
            const double a = -M_PI / 2.0 + M_PI * double(i) / double(kSegments);
            const double u = half + std::cos(a) * r, v = std::sin(a) * r;
            if (alongX)
                push(g.outline, u, v);
            else
                push(g.outline, v, u);
        }
        for (int i = 0; i <= kSegments; ++i) { // near cap, +90..+270 around (-half,0)
            const double a = M_PI / 2.0 + M_PI * double(i) / double(kSegments);
            const double u = -half + std::cos(a) * r, v = std::sin(a) * r;
            if (alongX)
                push(g.outline, u, v);
            else
                push(g.outline, v, u);
        }
        return g;
    }

    if (shape == PadShape::Octagon) {
        const double k = 0.41421356237309503; // tan(22.5 deg): the corner cut
        const double cx = hx * k, cy = hy * k;
        push(g.outline, -hx + cx, -hy); push(g.outline, hx - cx, -hy);
        push(g.outline, hx, -hy + cy); push(g.outline, hx, hy - cy);
        push(g.outline, hx - cx, hy); push(g.outline, -hx + cx, hy);
        push(g.outline, -hx, hy - cy); push(g.outline, -hx, -hy + cy);
        return g;
    }

    push(g.outline, -hx, -hy); push(g.outline, hx, -hy);
    push(g.outline, hx, hy); push(g.outline, -hx, hy);
    return g;
}

PadShape padShapeFromAltium(const Vec2d& size, int shapeCode)
{
    PadShape s = PadShape::Rect;
    if (shapeCode == 1)
        s = PadShape::Circle;
    else if (shapeCode == 3)
        s = PadShape::Octagon;
    const bool round = std::abs(size.x - size.y) < kSame;
    if (round && s != PadShape::Rect)
        s = PadShape::Circle;
    return s;
}

bool padFrame(const Entity& e, PadFrame& out)
{
    if (e.extra().value(QStringLiteral("pcb.role")).toString() != QLatin1String("pad"))
        return false;
    out.altiumLayer = e.extra().value(QStringLiteral("pcb.layer")).toInt(0);

    if (const auto* c = dynamic_cast<const CircleEntity*>(&e)) {
        out.centre = c->center();
        out.rotation = 0.0;
        out.shape = PadShape::Circle;
        out.size = PadSize{2.0 * c->radius(), 2.0 * c->radius()};
        return true;
    }
    const auto* p = dynamic_cast<const PolylineEntity*>(&e);
    if (!p || p->vertices().size() < 3)
        return false;
    const std::vector<PolyVertex>& verts = p->vertices();

    // The vertex count IS the shape: the reader draws a rectangle with four
    // corners, an octagon with eight and an oval with 34 (seventeen per cap).
    const int n = int(verts.size());
    PadShape shape = PadShape::Rect;
    if (n == 8)
        shape = PadShape::Octagon;
    else if (n == 34)
        shape = PadShape::Oval;
    else if (n != 4)
        return false;

    // Every shape the reader draws is centrally symmetric, so the mean of its
    // vertices is its centre — exactly, not approximately.
    Vec2d sum{0.0, 0.0};
    for (const PolyVertex& v : verts) {
        sum.x += v.pos.x;
        sum.y += v.pos.y;
    }
    out.centre = Vec2d{sum.x / n, sum.y / n};

    // The rotation, from the shape's own construction: a rectangle and an
    // octagon start on the edge that runs along +x, and an oval's apex is its
    // farthest point from the centre. For an oval that makes the frame's X the
    // LONG axis (an oval has one axis, not two orders of the same pair), so
    // padFrame of an oval always returns w >= h — and padGeometry reads the same
    // convention back, which is what makes the round trip exact.
    Vec2d dir;
    if (shape == PadShape::Oval) {
        double best = -1.0;
        Vec2d far;
        for (const PolyVertex& v : verts) {
            const Vec2d d{v.pos.x - out.centre.x, v.pos.y - out.centre.y};
            const double len2 = d.x * d.x + d.y * d.y;
            if (len2 > best) {
                best = len2;
                far = d;
            }
        }
        dir = far;
    } else {
        dir = Vec2d{verts[1].pos.x - verts[0].pos.x, verts[1].pos.y - verts[0].pos.y};
    }
    if (std::hypot(dir.x, dir.y) <= kSame) {
        // A degenerate first edge cannot state a rotation; a square or an
        // octagon read that way is axis-aligned, which is the only honest
        // answer the vertices give.
        out.rotation = 0.0;
    } else {
        out.rotation = std::atan2(dir.y, dir.x);
    }

    // The size, in the pad's own frame: the outline's extent along its axes.
    const double cs = std::cos(-out.rotation), sn = std::sin(-out.rotation);
    double maxX = 0.0, maxY = 0.0;
    for (const PolyVertex& v : verts) {
        const double dx = v.pos.x - out.centre.x, dy = v.pos.y - out.centre.y;
        maxX = std::max(maxX, std::abs(dx * cs - dy * sn));
        maxY = std::max(maxY, std::abs(dx * sn + dy * cs));
    }
    out.shape = shape;
    out.size = PadSize{2.0 * maxX, 2.0 * maxY};
    return true;
}

// ------------------------------------------------------------------- entries
bool PadLayerEntry::same(const PadLayerEntry& o) const
{
    if (hasSize != o.hasSize || hasAntipad != o.hasAntipad || thermal != o.thermal)
        return false;
    if (hasSize && (std::abs(size.w - o.size.w) > kSame || std::abs(size.h - o.size.h) > kSame))
        return false;
    if (hasAntipad && std::abs(antipad - o.antipad) > kSame)
        return false;
    if (thermal
        && (std::abs(spoke - o.spoke) > kSame || std::abs(gap - o.gap) > kSame))
        return false;
    return true;
}

const PadLayerEntry* PadStack::entry(int layer) const
{
    for (const auto& it : m_layers)
        if (it.first == layer)
            return &it.second;
    return nullptr;
}

bool PadStack::hasEntry(int layer) const
{
    return entry(layer) != nullptr;
}

const PadLayerEntry* PadStack::entryFor(int layer) const
{
    if (const PadLayerEntry* e = entry(layer))
        return e;
    if (layer > 1 && layer < 32) // an inner copper layer
        return entry(kInnerLayer);
    return nullptr;
}

void PadStack::setEntry(int layer, const PadLayerEntry& e)
{
    if (e.empty()) {
        removeEntry(layer);
        return;
    }
    for (auto& it : m_layers) {
        if (it.first == layer) {
            it.second = e;
            return;
        }
    }
    m_layers.emplace_back(layer, e);
    std::sort(m_layers.begin(), m_layers.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
}

void PadStack::removeEntry(int layer)
{
    m_layers.erase(std::remove_if(m_layers.begin(), m_layers.end(),
                                  [layer](const auto& it) { return it.first == layer; }),
                   m_layers.end());
}

std::vector<int> PadStack::layers() const
{
    std::vector<int> out;
    out.reserve(m_layers.size());
    for (const auto& it : m_layers)
        out.push_back(it.first);
    return out;
}

QStringList PadStack::tokens() const
{
    QStringList out;
    for (const auto& it : m_layers)
        out.append(it.first == kInnerLayer ? QStringLiteral("INNER")
                                           : pcbLayerField(it.first));
    return out;
}

PadSize PadStack::sizeOn(int layer, const PadSize& base) const
{
    const PadLayerEntry* e = entryFor(layer);
    if (e && e->hasSize)
        return e->size;
    return base;
}

namespace {

QJsonObject sizeJson(const PadSize& s)
{
    QJsonObject o;
    o.insert(QStringLiteral("w"), s.w);
    o.insert(QStringLiteral("h"), s.h);
    return o;
}

} // namespace

QJsonObject PadStack::toJson() const
{
    QJsonObject layers;
    for (const auto& it : m_layers) {
        const PadLayerEntry& e = it.second;
        QJsonObject o;
        if (e.hasSize)
            o.insert(QStringLiteral("size"), sizeJson(e.size));
        if (e.hasAntipad)
            o.insert(QStringLiteral("antipad"), e.antipad);
        if (e.thermal) {
            QJsonObject t;
            t.insert(QStringLiteral("spoke"), e.spoke);
            t.insert(QStringLiteral("gap"), e.gap);
            o.insert(QStringLiteral("thermal"), t);
        }
        layers.insert(it.first == kInnerLayer ? QStringLiteral("inner")
                                              : QString::number(it.first),
                      o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("layers"), layers);
    return root;
}

PadStack PadStack::fromJson(const QJsonObject& o)
{
    PadStack s;
    const QJsonObject layers = o.value(QStringLiteral("layers")).toObject();
    for (auto it = layers.constBegin(); it != layers.constEnd(); ++it) {
        bool ok = false;
        const int layer = it.key() == QLatin1String("inner") ? kInnerLayer
                                                            : it.key().toInt(&ok);
        if (layer != kInnerLayer && !ok)
            continue; // a key that is not a layer number is not read, not guessed
        const QJsonObject e = it.value().toObject();
        PadLayerEntry entry;
        if (e.contains(QStringLiteral("size"))) {
            const QJsonObject sz = e.value(QStringLiteral("size")).toObject();
            entry.hasSize = true;
            entry.size = PadSize{sz.value(QStringLiteral("w")).toDouble(),
                                 sz.value(QStringLiteral("h")).toDouble()};
        }
        if (e.contains(QStringLiteral("antipad"))) {
            entry.hasAntipad = true;
            entry.antipad = e.value(QStringLiteral("antipad")).toDouble();
        }
        if (e.contains(QStringLiteral("thermal"))) {
            const QJsonObject t = e.value(QStringLiteral("thermal")).toObject();
            entry.thermal = true;
            entry.spoke = t.value(QStringLiteral("spoke")).toDouble();
            entry.gap = t.value(QStringLiteral("gap")).toDouble();
        }
        s.setEntry(layer, entry);
    }
    return s;
}

PadStack padStackOf(const Entity& e)
{
    const QJsonValue v = e.extra().value(QLatin1String(kExtraKey));
    if (!v.isObject())
        return PadStack{};
    return PadStack::fromJson(v.toObject());
}

void setPadStack(Entity& e, const PadStack& s)
{
    if (s.empty())
        e.removeExtraValue(QLatin1String(kExtraKey));
    else
        e.setExtraValue(QLatin1String(kExtraKey), s.toJson());
}

QString padStackToText(const PadFrame& frame, const PadStack& s, const QString& field)
{
    QString out;
    const QString token = pcbLayerField(frame.altiumLayer);
    out += QStringLiteral("%1: drawn %2 x %3 mm, %4, on %5%6\n")
               .arg(field)
               .arg(frame.size.w, 0, 'f', 4)
               .arg(frame.size.h, 0, 'f', 4)
               .arg(padShapeToken(frame.shape))
               .arg(token.isEmpty() ? QString::number(frame.altiumLayer) : token)
               .arg(s.empty() ? QStringLiteral(" — no per-layer table (mono-dimensional)")
                              : QString());
    for (const int layer : s.layers()) {
        const PadLayerEntry* e = s.entry(layer);
        if (!e)
            continue;
        const QString label = layer == PadStack::kInnerLayer ? QStringLiteral("INNER (every inner layer)")
                                                             : pcbLayerField(layer);
        QString line = QStringLiteral("  %1: ").arg(label);
        QStringList parts;
        if (e->hasSize)
            parts << QStringLiteral("copper %1 x %2 mm")
                         .arg(e->size.w, 0, 'f', 4)
                         .arg(e->size.h, 0, 'f', 4);
        else
            parts << QStringLiteral("copper = the drawn size");
        if (e->hasAntipad)
            parts << QStringLiteral("antipad %1 mm (cleared, no connection)")
                         .arg(e->antipad, 0, 'f', 4);
        else if (e->thermal)
            parts << QStringLiteral("thermal spoke %1 mm, air gap %2 mm (connected)")
                         .arg(e->spoke, 0, 'f', 4)
                         .arg(e->gap, 0, 'f', 4);
        line += parts.join(QStringLiteral(" · "));
        out += line + QLatin1Char('\n');
    }
    return out;
}

} // namespace pcb
} // namespace viki
