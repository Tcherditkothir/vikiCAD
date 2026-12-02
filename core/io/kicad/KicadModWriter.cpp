#include "KicadModWriter.h"

#include <algorithm>
#include <cmath>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "pcb/FootprintLib.h"
#include "pcb/PadStack.h"

namespace viki {
namespace {

constexpr double kRadToDeg = 180.0 / M_PI;
constexpr double kDegToRad = M_PI / 180.0;
constexpr int kVersion = 20241229; // KiCad 9, the newest this reader knows

QString num6(double v)
{
    double r = std::round(v * 1e6) / 1e6;
    if (r == 0.0)
        r = 0.0; // folds -0.0, which would print "-0.000000"
    return QString::number(r, 'f', 6);
}
QString deg4(double v)
{
    double r = std::round(v * 1e4) / 1e4;
    if (r == 0.0)
        r = 0.0;
    return QString::number(r, 'f', 4);
}
// KiCad's string escaping, read back by the parser's own unescape.
QString quote(const QString& s)
{
    QString out = s;
    out.replace(QLatin1Char('\\'), QLatin1String("\\\\"));
    out.replace(QLatin1Char('"'), QLatin1String("\\\""));
    return out;
}
// The file's frame is Y DOWN; the document's is Y UP. One flip, mirrored by the
// reader's own.
QString xy(const Vec2d& p)
{
    return QStringLiteral("%1 %2").arg(num6(p.x), num6(-p.y));
}

QString extraString(const Entity& e, const char* tag)
{
    return e.extra().value(QString::fromLatin1(tag)).toString();
}
int extraInt(const Entity& e, const char* tag, int dflt)
{
    const QJsonValue v = e.extra().value(QString::fromLatin1(tag));
    return v.isDouble() ? int(v.toDouble()) : (v.isString() ? v.toString().toInt() : dflt);
}

// The layer a graphic or a text goes back to: the KiCad name the block carried,
// else the name of its code. Empty means "this code has no KiCad layer", which
// is a refusal, never a guess.
QString layerNameOf(const Entity& e, int code)
{
    const QString carried = extraString(e, "pcb.kicad_layer");
    if (!carried.isEmpty())
        return carried;
    return kicadLayerName(code);
}

// A tiny indenting writer: the file is meant to be READ and diffed.
struct Dump {
    QStringList lines;
    int indent = 0;
    void line(const QString& s)
    {
        lines << QString(indent * 2, QLatin1Char(' ')) + s;
    }
    QString text() const { return lines.join(QLatin1Char('\n')) + QLatin1Char('\n'); }
};

bool circleThrough(const Vec2d& a, const Vec2d& b, const Vec2d& c, Vec2d& centre, double& radius)
{
    const double d = 2.0 * (a.x * (b.y - c.y) + b.x * (c.y - a.y) + c.x * (a.y - b.y));
    if (std::abs(d) < 1e-12)
        return false;
    const double sa = a.x * a.x + a.y * a.y;
    const double sb = b.x * b.x + b.y * b.y;
    const double sc = c.x * c.x + c.y * c.y;
    centre = Vec2d{(sa * (b.y - c.y) + sb * (c.y - a.y) + sc * (a.y - b.y)) / d,
                   (sa * (c.x - b.x) + sb * (a.x - c.x) + sc * (b.x - a.x)) / d};
    radius = (a - centre).length();
    return radius > 0.0;
}

// Everything that must hold before a single byte is written.
bool validate(const KicadModFootprint& fp, QString& error)
{
    if (fp.name.trimmed().isEmpty()) {
        error = QStringLiteral("the footprint states no name");
        return false;
    }
    if (fp.name.contains(QLatin1Char('"')) || fp.name.contains(QLatin1Char('\n'))) {
        error = QStringLiteral("the name '%1' carries a quote or a newline, which the format's "
                               "own string syntax cannot hold unambiguously").arg(fp.name);
        return false;
    }
    if (fp.name.contains(QLatin1Char('/'))) {
        error = QStringLiteral("the name '%1' carries a '/': it names no file").arg(fp.name);
        return false;
    }
    if (fp.pads.empty() && fp.graphics.empty() && fp.texts.empty()) {
        error = QStringLiteral("footprint '%1' states nothing to write").arg(fp.name);
        return false;
    }
    for (const KicadModPad& p : fp.pads) {
        if (p.number.isEmpty()) {
            error = QStringLiteral("footprint '%1': a pad states no number").arg(fp.name);
            return false;
        }
        if (p.size.x <= 0.0 || p.size.y <= 0.0) {
            error = QStringLiteral("footprint '%1': pad '%2' states a non-positive size")
                        .arg(fp.name, p.number);
            return false;
        }
        if (p.shape == KicadPadShape::RoundRect
            && (p.roundrectRatio <= 0.0 || p.roundrectRatio > 0.5)) {
            error = QStringLiteral("footprint '%1': pad '%2' states a round-rect ratio of %3 — the "
                                   "format holds (0, 0.5]").arg(fp.name, p.number)
                        .arg(p.roundrectRatio);
            return false;
        }
        if (p.layers.isEmpty() && p.copperLayer == 0) {
            error = QStringLiteral("footprint '%1': pad '%2' states no layer").arg(fp.name, p.number);
            return false;
        }
        if (p.kind != KicadPadKind::Smd && !p.hasDrill()) {
            error = QStringLiteral("footprint '%1': pad '%2' is a through-hole pad with no drill — "
                                   "KiCad states the hole, and writing a thru_hole pad without one "
                                   "would produce a file its own checker rejects")
                        .arg(fp.name, p.number);
            return false;
        }
    }
    return true;
}

} // namespace

// ---------------------------------------------------------------- the encoder
QString kicadModText(const KicadModFootprint& fp)
{
    Dump d;
    d.line(QStringLiteral("(footprint \"%1\"").arg(quote(fp.name)));
    ++d.indent;
    d.line(QStringLiteral("(version %1)").arg(kVersion));
    d.line(QStringLiteral("(generator vikicad)"));
    const QString fpLayer = fp.layerName.isEmpty() ? kicadLayerName(fp.layer) : fp.layerName;
    d.line(QStringLiteral("(layer \"%1\")").arg(fpLayer.isEmpty() ? QStringLiteral("F.Cu") : fpLayer));
    if (!fp.descr.isEmpty())
        d.line(QStringLiteral("(descr \"%1\")").arg(quote(fp.descr)));
    if (!fp.tags.isEmpty())
        d.line(QStringLiteral("(tags \"%1\")").arg(quote(fp.tags)));
    if (!fp.attr.isEmpty())
        d.line(QStringLiteral("(attr %1)").arg(fp.attr));
    if (fp.heightMm > 0.0) {
        // The format states no height; KiCad preserves an unknown property
        // verbatim (measured on 9.0.8), so this is where ours travels.
        d.line(QStringLiteral("(property \"Height\" \"%1\")").arg(num6(fp.heightMm)));
    }

    for (const KicadModText& t : fp.texts) {
        const QString kind = t.kind.isEmpty() ? QStringLiteral("user") : t.kind;
        const QString layer = t.layerName.isEmpty() ? kicadLayerName(t.layer) : t.layerName;
        const QString at = t.rotationDeg != 0.0
                               ? QStringLiteral("%1 %2").arg(xy(t.position), deg4(t.rotationDeg))
                               : xy(t.position);
        d.line(QStringLiteral("(fp_text %1 \"%2\" (at %3) (layer \"%4\")")
                   .arg(kind, quote(t.text), at, layer));
        ++d.indent;
        d.line(QStringLiteral("(effects (font (size %1 %2) (thickness %3)))")
                   .arg(num6(t.height), num6(t.width), num6(t.thickness)));
        if (t.hidden)
            d.line(QStringLiteral("(hide yes)"));
        --d.indent;
        d.line(QStringLiteral(")"));
    }

    for (const KicadModGraphic& g : fp.graphics) {
        const QString layer = g.layerName.isEmpty() ? kicadLayerName(g.layer) : g.layerName;
        const QString stroke = QStringLiteral("(stroke (width %1) (type solid)) (layer \"%2\")")
                                   .arg(num6(g.width), layer);
        switch (g.kind) {
        case KicadGraphicKind::Line:
            if (g.pts.size() != 2)
                continue;
            d.line(QStringLiteral("(fp_line (start %1) (end %2)").arg(xy(g.pts[0]), xy(g.pts[1])));
            ++d.indent;
            d.line(stroke + QLatin1Char(')'));
            --d.indent;
            break;
        case KicadGraphicKind::Arc:
            if (g.pts.size() != 3)
                continue;
            d.line(QStringLiteral("(fp_arc (start %1) (mid %2) (end %3)")
                       .arg(xy(g.pts[0]), xy(g.pts[1]), xy(g.pts[2])));
            ++d.indent;
            d.line(stroke + QLatin1Char(')'));
            --d.indent;
            break;
        case KicadGraphicKind::Circle:
            if (g.pts.size() != 2)
                continue;
            d.line(QStringLiteral("(fp_circle (center %1) (end %2)").arg(xy(g.pts[0]), xy(g.pts[1])));
            ++d.indent;
            d.line(stroke
                   + QStringLiteral(" (fill %1))").arg(g.filled ? QStringLiteral("yes")
                                                                : QStringLiteral("no")));
            --d.indent;
            break;
        case KicadGraphicKind::Rect:
            if (g.pts.size() != 2)
                continue;
            d.line(QStringLiteral("(fp_rect (start %1) (end %2)").arg(xy(g.pts[0]), xy(g.pts[1])));
            ++d.indent;
            d.line(stroke
                   + QStringLiteral(" (fill %1))").arg(g.filled ? QStringLiteral("yes")
                                                                : QStringLiteral("no")));
            --d.indent;
            break;
        case KicadGraphicKind::Poly: {
            if (g.pts.size() < 3)
                continue;
            d.line(QStringLiteral("(fp_poly"));
            ++d.indent;
            d.line(QStringLiteral("(pts"));
            ++d.indent;
            for (const Vec2d& p : g.pts)
                d.line(QStringLiteral("(xy %1)").arg(xy(p)));
            --d.indent;
            d.line(QStringLiteral(")"));
            d.line(stroke
                   + QStringLiteral(" (fill %1)").arg(g.filled ? QStringLiteral("yes")
                                                               : QStringLiteral("no"))
                   + QLatin1Char(')'));
            --d.indent;
            break;
        }
        }
    }

    for (const KicadModPad& p : fp.pads) {
        QString layers;
        if (!p.layers.isEmpty()) {
            QStringList quoted;
            for (const QString& l : p.layers)
                quoted << QStringLiteral("\"%1\"").arg(l);
            layers = quoted.join(QLatin1Char(' '));
        } else if (p.copperLayer == 1) {
            layers = QStringLiteral("\"F.Cu\" \"F.Paste\" \"F.Mask\"");
        } else if (p.copperLayer == 32) {
            layers = QStringLiteral("\"B.Cu\" \"B.Paste\" \"B.Mask\"");
        } else {
            layers = QStringLiteral("\"*.Cu\" \"*.Mask\"");
        }
        QString at = xy(p.position);
        if (p.rotationDeg != 0.0)
            at += QLatin1Char(' ') + deg4(p.rotationDeg);
        d.line(QStringLiteral("(pad \"%1\" %2 %3 (at %4) (size %5 %6)")
                   .arg(p.number, kicadPadKindToken(p.kind), kicadPadShapeToken(p.shape), at,
                        num6(p.size.x), num6(p.size.y)));
        ++d.indent;
        if (p.hasDrill()) {
            const QString drill =
                p.ovalDrill()
                    ? QStringLiteral("(drill oval %1 %2)").arg(num6(p.drillX), num6(p.drillY))
                    : QStringLiteral("(drill %1)").arg(num6(p.drillX));
            if (p.drillOffset.x != 0.0 || p.drillOffset.y != 0.0) {
                d.line(drill.left(drill.size() - 1)
                       + QStringLiteral(" (offset %1))").arg(xy(p.drillOffset)));
            } else {
                d.line(drill);
            }
        }
        if (p.shape == KicadPadShape::RoundRect)
            d.line(QStringLiteral("(roundrect_rratio %1)").arg(num6(p.roundrectRatio)));
        if (p.shape == KicadPadShape::Trapezoid)
            d.line(QStringLiteral("(rect_delta %1 %2)").arg(num6(p.rectDeltaX), num6(p.rectDeltaY)));
        d.line(QStringLiteral("(layers %1)").arg(layers));
        --d.indent;
        d.line(QStringLiteral(")"));
    }

    for (const KicadModModel& m : fp.models) {
        d.line(QStringLiteral("(model \"%1\"").arg(quote(m.path)));
        ++d.indent;
        d.line(QStringLiteral("(offset (xyz %1 %2 %3))")
                   .arg(num6(m.offsetX), num6(m.offsetY), num6(m.offsetZ)));
        d.line(QStringLiteral("(scale (xyz %1 %2 %3))")
                   .arg(num6(m.scaleX), num6(m.scaleY), num6(m.scaleZ)));
        d.line(QStringLiteral("(rotate (xyz %1 %2 %3))")
                   .arg(deg4(m.rotateX), deg4(m.rotateY), deg4(m.rotateZ)));
        --d.indent;
        d.line(QStringLiteral(")"));
    }

    --d.indent;
    d.line(QStringLiteral(")"));
    return d.text();
}

// ----------------------------------------------------------------- the writer
KicadModWriteReport writeKicadModFile(const QString& path, const KicadModFootprint& fp)
{
    KicadModWriteReport r;
    r.path = path;
    QString error;
    if (!validate(fp, error)) {
        r.error = error;
        return r;
    }

    const QString text = kicadModText(fp);
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        r.error = QStringLiteral("cannot write %1: %2").arg(path, f.errorString());
        return r;
    }
    const QByteArray bytes = text.toUtf8();
    f.write(bytes);
    f.close();

    // THE FILE MUST BE ITS OWN FIXED POINT: read it back, write the re-read
    // result again, and require the same bytes. A writer that passed the first
    // read but not this one has a spelling it does not itself accept.
    const KicadModFootprint back = readKicadMod(path);
    if (!back.ok) {
        QFile::remove(path);
        r.error = QStringLiteral("the file just written does not read back: %1").arg(back.error);
        return r;
    }
    const QString again = kicadModText(back);
    if (again != text) {
        QFile::remove(path);
        r.error = QStringLiteral("the file just written is not its own fixed point: writing the "
                                 "re-read footprint produces different bytes");
        return r;
    }
    const QString written = kicadModFootprintDigest(fp);
    const QString reread = kicadModFootprintDigest(back);
    if (written != reread) {
        // Name WHICH field moved rather than hand back two hashes.
        const QStringList a = kicadModFootprintDigestLines(fp);
        const QStringList b = kicadModFootprintDigestLines(back);
        QString which;
        for (int i = 0; i < std::max(a.size(), b.size()); ++i) {
            const QString la = i < a.size() ? a[i] : QString();
            const QString lb = i < b.size() ? b[i] : QString();
            if (la != lb) {
                which = QStringLiteral("'%1' became '%2'").arg(la, lb);
                break;
            }
        }
        QFile::remove(path);
        r.error = QStringLiteral("the file reads back as a DIFFERENT footprint: %1").arg(which);
        return r;
    }

    r.ok = true;
    r.bytes = bytes.size();
    r.sha256 = QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    r.pads = int(fp.pads.size());
    r.graphics = int(fp.graphics.size());
    r.texts = int(fp.texts.size());
    r.models = int(fp.models.size());
    r.digest = reread;
    r.verified = true;
    return r;
}

std::vector<KicadModWriteReport> writeKicadModDirectory(const QString& dir,
                                                        const std::vector<KicadModFootprint>& fps)
{
    std::vector<KicadModWriteReport> out;
    QDir d(dir);
    if (!d.exists() && !QDir().mkpath(dir)) {
        KicadModWriteReport r;
        r.path = dir;
        r.error = QStringLiteral("cannot create the folder %1").arg(dir);
        out.push_back(r);
        return out;
    }
    for (const KicadModFootprint& fp : fps)
        out.push_back(writeKicadModFile(d.filePath(fp.name + QStringLiteral(".kicad_mod")), fp));
    return out;
}

// ----------------------------------------------------------- the inverse bridge
KicadModBlockExport kicadModFootprintFromBlock(const BlockDef& block)
{
    KicadModBlockExport res;
    KicadModFootprint fp;
    fp.name = block.name.trimmed();
    if (fp.name.isEmpty()) {
        res.error = QStringLiteral("the block states no name");
        return res;
    }
    fp.version = kVersion;
    fp.generator = QStringLiteral("vikicad");

    // The block's own metadata (pcb/FootprintLib.h): height, description, the
    // copper side, the tags. What it does not state is not invented.
    pcb::FootprintEntry meta;
    QString metaError;
    const bool hasMeta = pcb::footprintMeta(block.meta, meta, &metaError);
    if (hasMeta) {
        fp.heightMm = meta.heightMm;
        fp.descr = meta.description;
        fp.layer = meta.referenceLayer == 32 ? 32 : 1;
        // THE 3D REFERENCE back out (card LIB-5): KiCad states a path plus a
        // placement, so the native reference is written exactly as it is — no
        // file name reduction here, unlike Altium (which has no path field).
        if (meta.model.stated()) {
            KicadModModel m;
            m.path = meta.model.path;
            m.scaleX = meta.model.scaleX;
            m.scaleY = meta.model.scaleY;
            m.scaleZ = meta.model.scaleZ;
            m.offsetX = meta.model.offsetX;
            m.offsetY = meta.model.offsetY;
            m.offsetZ = meta.model.offsetZ;
            m.rotateX = meta.model.rotateX;
            m.rotateY = meta.model.rotateY;
            m.rotateZ = meta.model.rotateZ;
            fp.models.push_back(m);
        }
    } else {
        fp.layer = 1;
        res.notes << QStringLiteral("the block states no footprint metadata (%1): layer F.Cu, "
                                    "height 0 and the description empty are WRITTEN AS SUCH")
                         .arg(metaError);
    }
    fp.layerName = kicadLayerName(fp.layer);

    const Vec2d base = block.basePoint;
    if (base.x != 0.0 || base.y != 0.0) {
        res.notes << QStringLiteral("the block's base point (%1,%2) was subtracted: a library "
                                    "states every primitive from its origin")
                         .arg(base.x, 0, 'f', 4)
                         .arg(base.y, 0, 'f', 4);
    }

    for (const auto& up : block.entities) {
        const Entity& e = *up;
        const QString role = extraString(e, "pcb.role");
        const int layer = extraInt(e, "pcb.layer", 0);

        if (role == QLatin1String("pad")) {
            pcb::PadFrame frame;
            if (!pcb::padFrame(e, frame)) {
                res.error = QStringLiteral("footprint '%1': a pad draws an outline this writer "
                                           "does not know (a pad is a 4-, 8- or 34-vertex "
                                           "polyline or a circle)").arg(fp.name);
                return res;
            }
            KicadModPad p;
            p.number = extraString(e, "pcb.pad");
            if (p.number.isEmpty()) {
                res.notes << QStringLiteral("a pad with no designator was not carried: the format "
                                            "names a pad by its number");
                continue;
            }
            switch (frame.shape) {
            case pcb::PadShape::Rect: p.shape = KicadPadShape::Rect; break;
            case pcb::PadShape::Circle: p.shape = KicadPadShape::Circle; break;
            case pcb::PadShape::Oval: p.shape = KicadPadShape::Oval; break;
            case pcb::PadShape::Octagon:
                res.error = QStringLiteral("footprint '%1': pad '%2' is an OCTAGON, and KiCad "
                                           "states no octagon pad — refused rather than squared")
                                .arg(fp.name, p.number);
                return res;
            }
            p.position = frame.centre - base;
            p.rotationDeg = frame.rotation * kRadToDeg;
            p.size = Vec2d{frame.size.w, frame.size.h};
            const int code = frame.altiumLayer > 0 ? frame.altiumLayer : layer;
            if (code == 1) {
                p.layers = {QStringLiteral("F.Cu"), QStringLiteral("F.Paste"),
                            QStringLiteral("F.Mask")};
                p.copperLayer = 1;
                p.kind = KicadPadKind::Smd;
            } else if (code == 32) {
                p.layers = {QStringLiteral("B.Cu"), QStringLiteral("B.Paste"),
                            QStringLiteral("B.Mask")};
                p.copperLayer = 32;
                p.kind = KicadPadKind::Smd;
            } else if (code == 74) {
                // A through-hole pad: the document states no drill, so the file
                // cannot state a valid thru_hole pad. Named, not faked.
                res.error = QStringLiteral("footprint '%1': pad '%2' is on every copper layer "
                                           "(through-hole), and the block states no drill — KiCad "
                                           "rejects a thru_hole pad without a hole, so this is "
                                           "refused rather than written as a surface pad")
                                .arg(fp.name, p.number);
                return res;
            } else {
                res.error = QStringLiteral("footprint '%1': pad '%2' is on layer code %3, which is "
                                           "neither top copper, bottom copper nor every copper")
                                .arg(fp.name, p.number)
                                .arg(code);
                return res;
            }
            fp.pads.push_back(std::move(p));
            continue;
        }

        const PolylineEntity* poly = dynamic_cast<const PolylineEntity*>(&e);
        const TextEntity* text = dynamic_cast<const TextEntity*>(&e);

        if (role == QLatin1String("track") && poly) {
            const QString name = layerNameOf(e, layer);
            if (name.isEmpty()) {
                res.error = QStringLiteral("footprint '%1': a track sits on layer code %2, which "
                                           "has no KiCad layer name").arg(fp.name).arg(layer);
                return res;
            }
            const auto& verts = poly->vertices();
            if (verts.size() < 2)
                continue;
            const size_t segments = poly->isClosed() ? verts.size() : verts.size() - 1;
            for (size_t i = 0; i < segments; ++i) {
                KicadModGraphic g;
                g.kind = KicadGraphicKind::Line;
                g.pts = {verts[i].pos - base, verts[(i + 1) % verts.size()].pos - base};
                g.width = poly->width();
                g.layer = layer;
                g.layerName = name;
                fp.graphics.push_back(std::move(g));
            }
            continue;
        }

        if (role == QLatin1String("arc") && poly) {
            const QString name = layerNameOf(e, layer);
            if (name.isEmpty()) {
                res.error = QStringLiteral("footprint '%1': an arc sits on layer code %2, which has "
                                           "no KiCad layer name").arg(fp.name).arg(layer);
                return res;
            }
            const auto& verts = poly->vertices();
            if (verts.size() < 3) {
                res.notes << QStringLiteral("an arc with fewer than three points was not carried");
                continue;
            }
            const Vec2d first = verts.front().pos - base;
            const Vec2d last = verts.back().pos - base;
            // A closed sample is a full circle: KiCad has a form for it, and the
            // inverse bridge of the other gateway recovers circles the same way.
            if ((first - last).length() < 1e-9) {
                const Vec2d q0 = verts[0].pos - base;
                const Vec2d q1 = verts[verts.size() / 3].pos - base;
                const Vec2d q2 = verts[(2 * verts.size()) / 3].pos - base;
                Vec2d centre;
                double radius = 0.0;
                if (!circleThrough(q0, q1, q2, centre, radius)) {
                    res.error = QStringLiteral("footprint '%1': a full-circle arc's polyline is "
                                               "degenerate — no circle can be recovered from it")
                                    .arg(fp.name);
                    return res;
                }
                KicadModGraphic g;
                g.kind = KicadGraphicKind::Circle;
                g.pts = {centre, q0};
                g.width = poly->width();
                g.layer = layer;
                g.layerName = name;
                fp.graphics.push_back(std::move(g));
            } else {
                KicadModGraphic g;
                g.kind = KicadGraphicKind::Arc;
                g.pts = {first, verts[verts.size() / 2].pos - base, last};
                g.width = poly->width();
                g.layer = layer;
                g.layerName = name;
                fp.graphics.push_back(std::move(g));
            }
            res.notes << QStringLiteral("an arc was recovered from its %1-segment polyline (the "
                                        "block's own approximation)").arg(int(verts.size()) - 1);
            continue;
        }

        if (role == QLatin1String("fill") && poly) {
            const auto& verts = poly->vertices();
            if (verts.size() != 4) {
                res.notes << QStringLiteral("a fill with %1 vertices was not carried (a KiCad rect "
                                            "has four)").arg(int(verts.size()));
                continue;
            }
            const QString name = layerNameOf(e, layer);
            if (name.isEmpty()) {
                res.error = QStringLiteral("footprint '%1': a fill sits on layer code %2, which has "
                                           "no KiCad layer name").arg(fp.name).arg(layer);
                return res;
            }
            KicadModGraphic g;
            g.kind = KicadGraphicKind::Rect;
            g.pts = {verts[0].pos - base, verts[2].pos - base};
            g.filled = true;
            g.layer = layer;
            g.layerName = name;
            fp.graphics.push_back(std::move(g));
            continue;
        }

        if (role == QLatin1String("region") && poly) {
            const QString name = layerNameOf(e, layer);
            if (name.isEmpty()) {
                res.error = QStringLiteral("footprint '%1': a region sits on layer code %2, which "
                                           "has no KiCad layer name").arg(fp.name).arg(layer);
                return res;
            }
            KicadModGraphic g;
            g.kind = KicadGraphicKind::Poly;
            for (const PolyVertex& v : poly->vertices())
                g.pts.push_back(v.pos - base);
            // The ring is stated once: a repeated last point is the document's
            // way of closing it, and KiCad's polygon does not repeat.
            if (g.pts.size() > 1 && (g.pts.front() - g.pts.back()).length() < 1e-12)
                g.pts.pop_back();
            if (g.pts.size() < 3) {
                res.notes << QStringLiteral("a region with fewer than three points was not carried");
                continue;
            }
            g.filled = true;
            g.layer = layer;
            g.layerName = name;
            fp.graphics.push_back(std::move(g));
            continue;
        }

        if (role == QLatin1String("text") && text) {
            if (text->text().isEmpty() || !(text->height() > 0.0))
                continue;
            const QString name = layerNameOf(e, layer);
            if (name.isEmpty()) {
                res.error = QStringLiteral("footprint '%1': a text sits on layer code %2, which has "
                                           "no KiCad layer name").arg(fp.name).arg(layer);
                return res;
            }
            KicadModText t;
            t.text = text->text();
            t.kind = extraString(e, "pcb.kicad_text");
            if (t.kind.isEmpty())
                t.kind = QStringLiteral("user");
            t.position = text->position() - base;
            t.rotationDeg = text->rotation() * kRadToDeg;
            t.height = text->height();
            t.width = text->height();
            t.layer = layer;
            t.layerName = name;
            t.hidden = extraInt(e, "pcb.kicad_hidden", 0) != 0;
            fp.texts.push_back(std::move(t));
            continue;
        }
    }

    // A courtyard the block STATES but does not DRAW cannot be written: KiCad's
    // courtyard is geometry on F.CrtYd, and the block's metadata states only a
    // width and a height — the centre is not stated, so drawing one would be
    // inventing a placement. Named, never guessed (the `.PcbLib` writer has the
    // same limitation, for the same reason).
    if (hasMeta && meta.courtyardW > 0.0 && meta.courtyardH > 0.0) {
        bool drawn = false;
        for (const KicadModGraphic& g : fp.graphics)
            if (g.layer == 71)
                drawn = true;
        if (!drawn) {
            res.notes << QStringLiteral("the block states a courtyard of %1 x %2 mm but draws "
                                        "none: a KiCad courtyard is geometry on F.CrtYd, and the "
                                        "block's metadata states no centre — not written rather "
                                        "than placed by guess")
                             .arg(meta.courtyardW, 0, 'f', 3)
                             .arg(meta.courtyardH, 0, 'f', 3);
        }
    }

    // `attr` is DERIVED, and the derivation is a constant for a reason: the block
    // states no smd/through-hole attribute, and a pad on every copper layer is
    // REFUSED above (KiCad's `thru_hole` demands a drill the block cannot state).
    // Every footprint this writer produces is therefore surface-mount, and says
    // so rather than claiming a side it does not have.
    fp.attr = QStringLiteral("smd");

    if (fp.pads.empty() && fp.graphics.empty() && fp.texts.empty()) {
        res.error = QStringLiteral("footprint '%1' states nothing a .kicad_mod could hold")
                        .arg(fp.name);
        return res;
    }
    res.ok = true;
    res.footprint = std::move(fp);
    return res;
}

} // namespace viki
