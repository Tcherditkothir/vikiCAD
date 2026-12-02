#include "io/altium/Board6Io.h"

#include <algorithm>
#include <cmath>
#include <map>

#include <QHash>
#include <QRegularExpression>

#include "io/altium/Cfb.h"

// See io/altium/Board6Io.h for the measured frame. Two rules govern this file:
//
//   * NOTHING IS INFERRED FROM A NAME. An arc is flattened only after its own
//     numbers agree (centre at R from both ends, SAn/EAn on those ends); a
//     layer counts in the thickness only when it STATES a height.
//   * A GAP IS NAMED. A stream with no polygon, an outline with an arc this
//     reader cannot place, a stack with no height at all — each answers a
//     sentence a report can print, never a silent zero.
namespace viki {
namespace altium {
namespace {

// Altium states a length as text with its unit ("12.6mil", "0.4mil"). A bare
// number is read as mil — that is the unit both reference boards use for every
// coordinate of this stream, and reading it as mm would shrink a board 39x.
bool lengthMm(const QString& raw, double& out, QString* unit)
{
    QString s = raw.trimmed();
    if (s.isEmpty())
        return false;
    double factor = 0.0254; // mil
    QString u = QStringLiteral("mil");
    if (s.endsWith(QLatin1String("mil"), Qt::CaseInsensitive)) {
        s.chop(3);
    } else if (s.endsWith(QLatin1String("mm"), Qt::CaseInsensitive)) {
        s.chop(2);
        factor = 1.0;
        u = QStringLiteral("mm");
    } else if (s.endsWith(QLatin1String("in"), Qt::CaseInsensitive)) {
        s.chop(2);
        factor = 25.4;
        u = QStringLiteral("in");
    }
    bool ok = false;
    const double v = s.trimmed().toDouble(&ok);
    if (!ok)
        return false;
    out = v * factor;
    if (unit)
        *unit = u;
    return true;
}

// Every `|KEY=VALUE` of a record, last one wins (Altium writes a key once).
QHash<QString, QString> recordProps(const QString& text)
{
    QHash<QString, QString> kv;
    const QStringList parts = text.split(QLatin1Char('|'), Qt::SkipEmptyParts);
    for (const QString& p : parts) {
        const int eq = p.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        kv.insert(p.left(eq), p.mid(eq + 1).trimmed());
    }
    return kv;
}

// The stack, from `V9_STACK_LAYER<n>_*` (writer 5.x) or `LAYER_V8_<n>_*` (the
// older table of the same stream). Only the fields that STATE a height become
// physical layers; the rest of the table (overlay, paste, mechanical) has no
// thickness and is not part of the board's body.
void readStack(const QHash<QString, QString>& kv, Board6Info& out)
{
    const QRegularExpression v9(QStringLiteral("^V9_STACK_LAYER(\\d+)_(.+)$"));
    const QRegularExpression v8(QStringLiteral("^LAYER_V8_(\\d+)([A-Z]+)$"));
    std::map<int, QHash<QString, QString>> layers;
    QString source;
    for (auto it = kv.constBegin(); it != kv.constEnd(); ++it) {
        auto m = v9.match(it.key());
        if (m.hasMatch()) {
            layers[m.captured(1).toInt()].insert(m.captured(2), it.value());
            source = QStringLiteral("V9_STACK");
            continue;
        }
        m = v8.match(it.key());
        if (m.hasMatch()) {
            layers[m.captured(1).toInt()].insert(m.captured(2), it.value());
            if (source.isEmpty())
                source = QStringLiteral("LAYER_V8");
        }
    }
    out.stackSource = source;
    for (const auto& entry : layers) {
        const QHash<QString, QString>& f = entry.second;
        const QString name = f.value(QStringLiteral("NAME"));
        double height = 0.0;
        QString kind = QStringLiteral("other");
        QString unit;
        double copper = 0.0, diel = 0.0;
        const bool hasCopper = lengthMm(f.value(QStringLiteral("COPTHICK")), copper, &unit);
        const bool hasDiel = lengthMm(f.value(QStringLiteral("DIELHEIGHT")), diel, &unit);
        if (hasCopper) {
            height = copper;
            kind = QStringLiteral("copper");
        } else if (hasDiel) {
            height = diel;
            const QString material = f.value(QStringLiteral("DIELMATERIAL"));
            const QString dielType = f.value(QStringLiteral("DIELTYPE"));
            if (dielType == QLatin1String("3")
                || material.contains(QLatin1String("Solder"), Qt::CaseInsensitive))
                kind = QStringLiteral("solder-resist");
            else if (material.contains(QLatin1String("prepreg"), Qt::CaseInsensitive))
                kind = QStringLiteral("prepreg");
            else
                kind = QStringLiteral("core");
        } else {
            continue; // a layer of the stack table with no physical height
        }
        BoardStackLayer layer;
        layer.name = name;
        layer.kind = kind;
        layer.heightMm = height;
        layer.material = f.value(QStringLiteral("DIELMATERIAL"));
        out.stack.push_back(layer);
        out.stackThicknessMm += height;
    }
    if (out.stackSource.isEmpty())
        out.stackSource.clear();
}

// The outline polygon, from the nested object's `KINDn`/`VXn`/`VYn` run.
// `cx/cy/sa/ea/r` are only meaningful for an arc vertex.
struct OutlineVertex {
    Vec2d p;
    bool arc = false;
    Vec2d centre;
    double startDeg = 0.0;
    double endDeg = 0.0;
    double radius = 0.0;
    bool numbersOk = false; // the arc's own numbers agree with its two ends
};

constexpr int kArcSegments = 16; // the flattening convention of io/PcbDocIo.cpp (addArc)
constexpr double kArcFitMm = 0.01;   // centre-to-end distance, mm
constexpr double kArcFitDeg = 0.05;  // stated vs measured angle, degrees

double normaliseDeg(double deg)
{
    deg = std::fmod(deg, 360.0);
    return deg < 0.0 ? deg + 360.0 : deg;
}

// An arc is usable only when its own numbers place it: the centre at R from the
// arc's start AND from the next vertex, and SAn/EAa on the angles of those two
// points (1e-3 deg on S5M0PCBB1, measured). A file that states something else is
// refused by name rather than drawn from a rotation that does not hold.
bool arcFits(const OutlineVertex& v, const Vec2d& next)
{
    const double dStart = std::hypot(v.p.x - v.centre.x, v.p.y - v.centre.y);
    const double dNext = std::hypot(next.x - v.centre.x, next.y - v.centre.y);
    if (std::abs(dStart - v.radius) > kArcFitMm || std::abs(dNext - v.radius) > kArcFitMm)
        return false;
    const double aStart =
        normaliseDeg(std::atan2(v.p.y - v.centre.y, v.p.x - v.centre.x) * 180.0 / M_PI);
    const double aNext =
        normaliseDeg(std::atan2(next.y - v.centre.y, next.x - v.centre.x) * 180.0 / M_PI);
    auto diff = [](double a, double b) {
        const double d = std::abs(normaliseDeg(a) - normaliseDeg(b));
        return std::min(d, 360.0 - d);
    };
    return diff(aStart, v.startDeg) <= kArcFitDeg && diff(aNext, v.endDeg) <= kArcFitDeg;
}

} // namespace

Board6Info readBoard6(const QByteArray& data)
{
    Board6Info out;
    int off = 0;
    QHash<QString, QString> kv;
    int records = 0;
    // The stream is a run of `u32 length + text` records. A record whose length
    // runs past the stream is a framing bug: stop and say so.
    while (off + 4 <= data.size()) {
        const int len = int(rd32(data, off));
        off += 4;
        if (len < 0 || off + len > data.size()) {
            out.warnings << QStringLiteral("Board6: record %1 states %2 bytes but the stream "
                                           "ends %3 bytes later — the rest is not read")
                                .arg(records)
                                .arg(len)
                                .arg(data.size() - off);
            break;
        }
        const QString text = QString::fromLatin1(data.constData() + off, len);
        off += len;
        ++records;
        // Later keys win, and the outline lives in the LAST nested object of the
        // record — so merging records is exactly what we want (a board states one
        // outline; a second one would be a new record and a named warning).
        const QHash<QString, QString> props = recordProps(text);
        for (auto it = props.constBegin(); it != props.constEnd(); ++it)
            kv.insert(it.key(), it.value());
    }
    if (records == 0) {
        out.outline.error = QStringLiteral("Board6 states no record — this board carries no "
                                           "outline in that stream");
        return out;
    }

    readStack(kv, out);

    // ------------------------------------------------------------- the outline
    // Vertices are numbered until the first missing index; the closing point may
    // be repeated (S5M0PCBA1 states 13 vertices for a 12-corner board, the 13th
    // equal to the 1st) and is dropped.
    std::vector<OutlineVertex> verts;
    QString unitSeen;
    for (int i = 0;; ++i) {
        const QString key = QStringLiteral("VX%1").arg(i);
        if (!kv.contains(key))
            break;
        double x = 0.0, y = 0.0;
        QString unit;
        if (!lengthMm(kv.value(key), x, &unit) || !lengthMm(kv.value(QStringLiteral("VY%1").arg(i)), y, &unit)) {
            out.outline.error = QStringLiteral("Board6: vertex %1 is not a length (%2, %3)")
                                    .arg(i)
                                    .arg(kv.value(key), kv.value(QStringLiteral("VY%1").arg(i)));
            return out;
        }
        if (unitSeen.isEmpty())
            unitSeen = unit;
        OutlineVertex v;
        v.p = Vec2d{x, y};
        const QString kind = kv.value(QStringLiteral("KIND%1").arg(i), QStringLiteral("0"));
        v.arc = kind != QLatin1String("0");
        if (v.arc) {
            double cx = 0.0, cy = 0.0, r = 0.0;
            if (!lengthMm(kv.value(QStringLiteral("CX%1").arg(i)), cx, nullptr)
                || !lengthMm(kv.value(QStringLiteral("CY%1").arg(i)), cy, nullptr)
                || !lengthMm(kv.value(QStringLiteral("R%1").arg(i)), r, nullptr)) {
                out.outline.error = QStringLiteral("Board6: vertex %1 is an arc (KIND %2) whose "
                                                   "centre or radius is not a length")
                                        .arg(i)
                                        .arg(kind);
                return out;
            }
            v.centre = Vec2d{cx, cy};
            v.radius = r;
            bool okS = false, okE = false;
            v.startDeg = kv.value(QStringLiteral("SA%1").arg(i)).toDouble(&okS);
            v.endDeg = kv.value(QStringLiteral("EA%1").arg(i)).toDouble(&okE);
            if (!okS || !okE) {
                out.outline.error = QStringLiteral("Board6: vertex %1 is an arc (KIND %2) whose "
                                                   "SA/EA are not angles")
                                        .arg(i)
                                        .arg(kind);
                return out;
            }
        }
        verts.push_back(v);
    }
    out.outline.layer = kv.value(QStringLiteral("LAYER"));
    if (verts.size() >= 2) {
        const Vec2d& a = verts.front().p;
        const Vec2d& b = verts.back().p;
        if (std::hypot(a.x - b.x, a.y - b.y) < 1e-6)
            verts.pop_back();
    }
    if (verts.size() < 3) {
        out.outline.error = QStringLiteral("Board6 states %1 vertex/vertices — an outline needs "
                                           "at least 3").arg(verts.size());
        return out;
    }

    // Arcs first: a refused arc means the ring is not the board's contour.
    for (size_t i = 0; i < verts.size(); ++i) {
        if (!verts[i].arc)
            continue;
        const Vec2d& next = verts[(i + 1) % verts.size()].p;
        if (!arcFits(verts[i], next)) {
            out.outline.error =
                QStringLiteral("Board6: vertex %1 states an ARC (KIND 1, centre %2,%3 mm, "
                               "R %4 mm, %5..%6 deg) whose numbers do not place it on its two "
                               "ends — refused, not drawn from a guess")
                    .arg(i)
                    .arg(verts[i].centre.x, 0, 'f', 3)
                    .arg(verts[i].centre.y, 0, 'f', 3)
                    .arg(verts[i].radius, 0, 'f', 3)
                    .arg(verts[i].startDeg, 0, 'f', 2)
                    .arg(verts[i].endDeg, 0, 'f', 2);
            return out;
        }
        verts[i].numbersOk = true;
        ++out.outline.arcs;
    }

    for (size_t i = 0; i < verts.size(); ++i) {
        const OutlineVertex& v = verts[i];
        out.outline.vertices.push_back(v.p);
        if (!v.arc)
            ++out.outline.segments;
        if (!v.arc)
            continue;
        // Flatten the arc from this vertex to the NEXT one, counter-clockwise,
        // with the same 16 segments the .PcbDoc reader gives every drawn arc.
        double span = normaliseDeg(v.endDeg - v.startDeg);
        if (span < 1e-9)
            span = 360.0;
        for (int k = 1; k < kArcSegments; ++k) {
            const double a = (v.startDeg + span * double(k) / double(kArcSegments)) * M_PI / 180.0;
            out.outline.vertices.push_back(
                Vec2d{v.centre.x + v.radius * std::cos(a), v.centre.y + v.radius * std::sin(a)});
        }
    }
    if (out.outline.arcs > 0)
        out.warnings << QStringLiteral("Board6: %1 arc(s) in the outline, flattened to %2 "
                                       "segment(s) each (the .PcbDoc reader's convention) after "
                                       "checking each centre/radius/angle against its two ends")
                            .arg(out.outline.arcs)
                            .arg(kArcSegments);

    // Area by the shoelace formula, on the ring as it will be extruded, plus the
    // box the board occupies — two numbers a substrate measurement can be
    // confronted to.
    double twice = 0.0;
    out.outline.xMin = out.outline.xMax = out.outline.vertices.front().x;
    out.outline.yMin = out.outline.yMax = out.outline.vertices.front().y;
    const size_t n = out.outline.vertices.size();
    for (size_t i = 0; i < n; ++i) {
        const Vec2d& a = out.outline.vertices[i];
        const Vec2d& b = out.outline.vertices[(i + 1) % n];
        twice += a.x * b.y - b.x * a.y;
        out.outline.xMin = std::min(out.outline.xMin, a.x);
        out.outline.xMax = std::max(out.outline.xMax, a.x);
        out.outline.yMin = std::min(out.outline.yMin, a.y);
        out.outline.yMax = std::max(out.outline.yMax, a.y);
    }
    out.outline.areaMm2 = std::abs(twice) * 0.5;
    if (out.outline.areaMm2 <= 1e-9) {
        out.outline.error = QStringLiteral("Board6: the outline encloses no area (a degenerate "
                                           "ring of %1 vertices)").arg(n);
        return out;
    }
    if (!unitSeen.isEmpty() && unitSeen != QLatin1String("mil"))
        out.warnings << QStringLiteral("Board6: the outline is stated in %1 — read as such")
                            .arg(unitSeen);
    out.outline.ok = true;
    return out;
}

} // namespace altium
} // namespace viki
