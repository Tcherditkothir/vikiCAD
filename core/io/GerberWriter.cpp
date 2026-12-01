#include "GerberWriter.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>

#include "Version.h"
#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "geom/GeomUtil.h"
#include "io/GerberIo.h"
#include "pcb/LayerTable.h"
#include "pcb/PadStack.h"

namespace viki {
namespace {

// %FSLAX46Y46: absolute, leading zeros omitted, 4 integer + 6 decimal digits.
constexpr double kCoordScale = 1e6;         // coordinate unit = 1e-6 mm
constexpr double kMaxCoordMm = 9999.999999; // 4 integer digits
constexpr double kParamTol = 1e-6;          // aperture dedup tolerance, mm
constexpr double kAngTol = 1e-9;            // insert rotation tolerance, rad

double roundParam(double v)
{
    const double r = std::round(v * 1e6) / 1e6;
    return r == 0.0 ? 0.0 : r; // normalize -0
}

// Aperture/macro parameter: fixed 6 decimals (= the coordinate resolution),
// trailing zeros trimmed.
QString fmtParam(double v)
{
    QString s = QString::number(roundParam(v), 'f', 6);
    while (s.endsWith(QLatin1Char('0')))
        s.chop(1);
    if (s.endsWith(QLatin1Char('.')))
        s.chop(1);
    return s;
}

// Macro names we re-emit verbatim must be valid RS-274X names.
bool validMacroName(const QString& name)
{
    if (name.isEmpty() || !name[0].isLetter())
        return false;
    for (const QChar c : name)
        if (!c.isLetterOrNumber() && c != QLatin1Char('_'))
            return false;
    return true;
}

// PCB-EXPORT-POUR (issue #18) — a pour read from a .PcbDoc is not a hatch. The
// reader writes each island of the fill as a CLOSED POLYLINE of width 0 tagged
// `pcb.role = region`, and each cut-out as another one tagged `region_hole`
// (io/PcbDocIo.cpp, Regions6). Those are AREAS, not strokes: stroked with a
// zero-size aperture they drew nothing, so the ground plane was missing from the
// export — measured on S5M0PCBA1 as 5.99 % ink against the reference's 80.70 %.
// They are written as G36/G37, the same image `writeRegion(h)` gives a SOLID
// hatch, one region per island with its holes nested (Gerber fills by contour
// depth, so a contour inside a contour is a hole).
bool isPourRole(const QString& role)
{
    return role == QLatin1String("region") || role == QLatin1String("region_hole");
}

// PCB-EXPORT-PAD (issue #19) — the same mistake, on the two families the pour
// work left behind. The .PcbDoc reader draws a non-round pad as a CLOSED
// polyline of width 0 tagged `pcb.role = pad`, a fill as another one tagged
// `fill`, and a round pad / a via as a CircleEntity of the same tags. All of
// them are AREAS: stroked with a zero-size aperture a pad came out as its own
// hairline outline and a via as nothing at all — measured on S5M0PCBA1 as
// 6.58 pt (top) / 6.43 pt (bottom) of missing copper. They leave as G36/G37
// filled contours now, the image the reference Gerber gives the same objects.
bool isFilledStrokeRole(const QString& role)
{
    return role == QLatin1String("pad") || role == QLatin1String("fill");
}

// A circle that is an AREA rather than a drawn circle: a drill hit (the Excellon
// importer's `plated` tag), a round pad, a via.
bool isFilledCircleRole(const Entity& e, const QString& role)
{
    return e.extra().contains(QLatin1String("plated")) ||
           role == QLatin1String("via") || role == QLatin1String("pad");
}

// The Altium layer code of a document layer, 0 when the name is not in the
// table (a plain Gerber layer called "L", say).
int altiumCodeOf(const QString& layerName)
{
    for (int code = 1; code <= 74; ++code)
        if (pcb::pcbLayerInfo(code).name == layerName)
            return code;
    return 0;
}

// Even-odd containment — the rule `pcb::ringContains` gives the pour model, and
// the only thing that says which island a cut-out belongs to (the file lists a
// zone's islands first and its holes after, so "the one before it" is wrong).
bool ringContains(const std::vector<Vec2d>& ring, const Vec2d& p)
{
    bool in = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Vec2d& a = ring[i];
        const Vec2d& b = ring[j];
        if ((a.y > p.y) != (b.y > p.y) &&
            p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
            in = !in;
    }
    return in;
}

// The ring of a pour polyline: its vertices' positions. The reader and the fill
// writer both store straight rings (bulge 0) — a pour's boundary is drawn as the
// file states it, and a cut-out is the same ring the DRC measures.
std::vector<Vec2d> ringOf(const PolylineEntity& pl)
{
    std::vector<Vec2d> out;
    out.reserve(pl.vertices().size());
    for (const PolyVertex& v : pl.vertices())
        out.push_back(v.pos);
    return out;
}

// One camMeta aperture entry ({"shape","params","hole"?,"macro"?}), decoded.
struct CamAperture {
    bool valid = false;
    QString shape;
    std::vector<double> params;
    double hole = 0.0;
    QString macro;
};

class LayerWriter {
public:
    LayerWriter(const Document& doc, const Layer& layer) : m_doc(doc), m_layer(layer)
    {
        m_camAps = layer.camMeta.value(QLatin1String("apertures")).toObject();
        m_camMacros = layer.camMeta.value(QLatin1String("macros")).toObject();
        // Verbatim macro names own their name up front so generated outline
        // macros can never collide with one emitted later.
        for (auto it = m_camMacros.constBegin(); it != m_camMacros.constEnd(); ++it)
            m_macroNames.insert(it.key());
        // Which copper layers this board actually has, by Altium code — the same
        // set the DRC uses to place a multi-layer pad and a via's span.
        m_layerCode = altiumCodeOf(layer.name);
        for (const Layer& l : doc.layers()) {
            const int code = altiumCodeOf(l.name);
            if (pcb::isCopperLayer(code))
                m_boardCopper.push_back(code);
        }
        std::sort(m_boardCopper.begin(), m_boardCopper.end());
    }

    GerberExportResult run(QByteArray& out)
    {
        if (!m_layer.camMeta.value(QLatin1String("tools")).toObject().isEmpty())
            warn(QStringLiteral("layer '%1' is a drill layer — exported as Gerber "
                                "graphics, use an Excellon export for fabrication")
                     .arg(m_layer.name));

        indexPourRegions();
        writePourRegions();
        // The paste / solder openings the pads carry, on a mask layer only.
        writeMaskOpenings();

        for (const EntityId id : m_doc.drawOrder()) {
            const Entity* e = m_doc.entity(id);
            if (!e || !producesOnThisLayer(*e))
                continue;
            writeEntity(*e);
        }

        if (!m_rangeError.isEmpty()) {
            m_res.error = m_rangeError;
            return std::move(m_res);
        }
        if (m_res.entities == 0)
            warn(QStringLiteral("layer '%1' has no exportable entities — "
                                "writing an empty (header-only) file")
                     .arg(m_layer.name));

        QStringList f;
        f << QStringLiteral("G04 Layer %1 exported by VikiCAD %2*")
                 .arg(m_layer.name, QLatin1String(versionString()));
        // X2 metadata in Altium's COMMENT form (G04 #@! ...): X2-aware
        // consumers (our importer included) still read it, while pre-X2
        // viewers see a plain comment. A naked %TF...*% is legal X2 but
        // made gerbv log "CRITICAL: Unknown RS-274X extension %TF%" on
        // every exported file — noise a fab's older viewer would repeat.
        f << QStringLiteral("G04 #@! TF.GenerationSoftware,VikiCAD,VikiCAD,") +
                 QLatin1String(versionString()) + QStringLiteral("*");
        f << QStringLiteral("%FSLAX46Y46*%") << QStringLiteral("%MOMM*%");
        f += m_amBlocks;
        f += m_adLines;
        if (m_adLines.isEmpty()) {
            // No %AD at all (a regions-only layer — e.g. a keepout zone —
            // flashes/strokes nothing): pre-X2 sniffers count aperture
            // definitions and would report "Most likely found a RS-274D
            // file". One unused aperture keeps the file self-identifying
            // as RS-274X everywhere; it draws nothing.
            f << QStringLiteral(
                "G04 no aperture used (regions only) — D10 is a placeholder "
                "so RS-274D sniffers recognize RS-274X*");
            f << QStringLiteral("%ADD10C,0.1*%");
        }
        f << QStringLiteral("G75*") << QStringLiteral("G01*");
        f += m_body;
        f << QStringLiteral("M02*");
        out = (f.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();

        m_res.apertures = m_adLines.size();
        m_res.ok = true;
        return std::move(m_res);
    }

private:
    // ---- warnings (deduplicated verbatim: footprint-level messages repeat
    // for every flash of the same pad otherwise) ----------------------------
    void warn(const QString& msg)
    {
        if (m_warned.contains(msg))
            return;
        m_warned.insert(msg);
        m_res.warnings << msg;
    }

    // ---- coordinate words --------------------------------------------------
    QString coordNum(double mm)
    {
        if (std::fabs(mm) > kMaxCoordMm + 1e-9 && m_rangeError.isEmpty())
            m_rangeError = QStringLiteral(
                "coordinate %1 mm exceeds the %FSLAX46Y46 range (+-9999.999999)")
                               .arg(mm);
        return QString::number(qlonglong(std::llround(mm * kCoordScale)));
    }
    QString xy(const Vec2d& p)
    {
        return QStringLiteral("X") + coordNum(p.x) + QStringLiteral("Y") + coordNum(p.y);
    }
    QString ij(const Vec2d& v)
    {
        return QStringLiteral("I") + coordNum(v.x) + QStringLiteral("J") + coordNum(v.y);
    }

    // ---- modal state -------------------------------------------------------
    void setDark(bool dark)
    {
        if (dark == m_dark)
            return;
        m_body << (dark ? QStringLiteral("%LPD*%") : QStringLiteral("%LPC*%"));
        m_dark = dark;
    }
    void setAperture(int dcode)
    {
        if (dcode == m_curAp)
            return;
        m_body << QStringLiteral("D%1*").arg(dcode);
        m_curAp = dcode;
    }
    void setInterp(int g) // 1 linear, 2 CW, 3 CCW
    {
        if (g == m_interp)
            return;
        m_body << QStringLiteral("G0%1*").arg(g);
        m_interp = g;
    }
    // The same word, unconditionally: INSIDE a G36 region the interpolation mode
    // is NOT read from the previous block by every consumer — measured with gerbv
    // on S5M0PCBA1 (PCB-EXPORT-PAD, issue #19): 176 full-circle pad/via regions,
    // only the 6 that carried their own G03 drew anything; the 170 followers,
    // which relied on the modal state, came out as zero-length straight lines,
    // i.e. as nothing. Every contour therefore states its own mode.
    void forceInterp(int g)
    {
        m_body << QStringLiteral("G0%1*").arg(g);
        m_interp = g;
    }

    // ---- aperture registry (dedup on shape + params rounded to 1e-6) ------
    int registerStd(char kind, std::vector<double> params, double hole)
    {
        for (double& v : params)
            v = roundParam(v);
        hole = roundParam(hole);
        if (hole < kParamTol)
            hole = 0.0;
        QString key = QString(QLatin1Char(kind));
        for (const double v : params)
            key += QLatin1Char(':') + fmtParam(v);
        if (hole > 0)
            key += QStringLiteral(":H") + fmtParam(hole);
        const auto it = m_dcodeByKey.constFind(key);
        if (it != m_dcodeByKey.constEnd())
            return it.value();
        const int d = m_nextDcode++;
        QStringList fields;
        for (const double v : params)
            fields << fmtParam(v);
        if (hole > 0)
            fields << fmtParam(hole);
        m_adLines << QStringLiteral("%ADD") + QString::number(d) + QLatin1Char(kind) +
                         QLatin1Char(',') + fields.join(QLatin1Char('X')) +
                         QStringLiteral("*%");
        m_dcodeByKey.insert(key, d);
        return d;
    }

    // Re-emits a %AM body VERBATIM (camMeta "macros" rows: [code, p...]).
    int registerMacro(const QString& name, const QJsonArray& prims)
    {
        const QString key = QStringLiteral("M:") + name;
        const auto it = m_dcodeByKey.constFind(key);
        if (it != m_dcodeByKey.constEnd())
            return it.value();
        QStringList lines;
        lines << QStringLiteral("AM") + name + QStringLiteral("*");
        for (const QJsonValue& pv : prims) {
            const QJsonArray row = pv.toArray();
            if (row.isEmpty())
                return -1;
            QStringList fields;
            fields << QString::number(row[0].toInt());
            for (int k = 1; k < row.size(); ++k)
                fields << fmtParam(row[k].toDouble());
            lines << fields.join(QLatin1Char(',')) + QStringLiteral("*");
        }
        if (lines.size() < 2)
            return -1;
        m_amBlocks << QLatin1Char('%') + lines.join(QLatin1Char('\n')) + QLatin1Char('%');
        const int d = m_nextDcode++;
        m_adLines << QStringLiteral("%ADD") + QString::number(d) + name +
                         QStringLiteral("*%");
        m_dcodeByKey.insert(key, d);
        m_macroNames.insert(name);
        return d;
    }

    // Fallback: the flash footprint as an outline macro (primitive 4, one per
    // ring), points relative to the flash origin. Deduplicated on geometry.
    int registerOutline(const std::vector<std::vector<Vec2d>>& rings, const QString& why)
    {
        QString key = QStringLiteral("O");
        for (const auto& ring : rings) {
            key += QLatin1Char('|');
            for (const Vec2d& p : ring)
                key += QString::number(qlonglong(std::llround(p.x * kCoordScale))) +
                       QLatin1Char(',') +
                       QString::number(qlonglong(std::llround(p.y * kCoordScale))) +
                       QLatin1Char(';');
        }
        const auto it = m_dcodeByKey.constFind(key);
        if (it != m_dcodeByKey.constEnd())
            return it.value();
        QString name;
        do
            name = QStringLiteral("VKOUT%1").arg(++m_outlineSeq);
        while (m_macroNames.contains(name));
        m_macroNames.insert(name);
        QStringList lines;
        lines << QStringLiteral("AM") + name + QStringLiteral("*");
        for (const auto& ring : rings) {
            QStringList fields;
            fields << QStringLiteral("4") << QStringLiteral("1")
                   << QString::number(ring.size());
            for (const Vec2d& p : ring)
                fields << fmtParam(p.x) << fmtParam(p.y);
            fields << fmtParam(ring.front().x) << fmtParam(ring.front().y); // close
            fields << QStringLiteral("0");                                  // rotation
            lines << fields.join(QLatin1Char(',')) + QStringLiteral("*");
        }
        m_amBlocks << QLatin1Char('%') + lines.join(QLatin1Char('\n')) + QLatin1Char('%');
        const int d = m_nextDcode++;
        m_adLines << QStringLiteral("%ADD") + QString::number(d) + name +
                         QStringLiteral("*%");
        m_dcodeByKey.insert(key, d);
        warn(QStringLiteral("aperture rebuilt as outline macro '%1' (%2)").arg(name, why));
        return d;
    }

    // ---- camMeta lookups ---------------------------------------------------
    CamAperture camAperture(int dcode) const
    {
        CamAperture out;
        const QJsonObject e =
            m_camAps.value(QStringLiteral("D%1").arg(dcode)).toObject();
        if (e.isEmpty())
            return out;
        out.shape = e.value(QLatin1String("shape")).toString();
        for (const QJsonValue& v : e.value(QLatin1String("params")).toArray())
            out.params.push_back(v.toDouble());
        out.hole = e.value(QLatin1String("hole")).toDouble(0.0);
        out.macro = e.value(QLatin1String("macro")).toString();
        out.valid = !out.shape.isEmpty();
        return out;
    }

    // The original aperture, re-registered unchanged.
    int registerCam(const CamAperture& ap)
    {
        if (ap.shape == QLatin1String("Circle") && ap.params.size() >= 1)
            return registerStd('C', {ap.params[0]}, ap.hole);
        if (ap.shape == QLatin1String("Rect") && ap.params.size() >= 2)
            return registerStd('R', {ap.params[0], ap.params[1]}, ap.hole);
        if (ap.shape == QLatin1String("Obround") && ap.params.size() >= 2)
            return registerStd('O', {ap.params[0], ap.params[1]}, ap.hole);
        if (ap.shape == QLatin1String("Polygon") && ap.params.size() >= 3)
            return registerStd('P', {ap.params[0], ap.params[1], ap.params[2]},
                               ap.hole);
        if (ap.shape == QLatin1String("Macro") && validMacroName(ap.macro)) {
            const QJsonArray prims = m_camMacros.value(ap.macro).toArray();
            if (!prims.isEmpty())
                return registerMacro(ap.macro, prims);
        }
        return -1;
    }

    // Rings of a camMeta macro, via the importer's own evaluator (so stroke
    // width checks agree with what the import baked into the block).
    std::vector<std::vector<Vec2d>> macroRings(const QString& name) const
    {
        const QJsonArray prims = m_camMacros.value(name).toArray();
        if (prims.isEmpty())
            return {};
        GerberFile tmp;
        GerberMacro macro;
        macro.name = name;
        for (const QJsonValue& pv : prims) {
            const QJsonArray row = pv.toArray();
            if (row.isEmpty())
                return {};
            GerberMacroPrim p;
            p.code = row[0].toInt();
            for (int k = 1; k < row.size(); ++k)
                p.params.push_back(row[k].toDouble());
            macro.prims.push_back(std::move(p));
        }
        tmp.macros[name] = std::move(macro);
        GerberAperture ap;
        ap.kind = 'M';
        ap.macroName = name;
        QStringList scratch;
        return gerberApertureRings(ap, tmp, scratch);
    }

    // Stroke width the importer derived from this aperture (-1 = unknown).
    double camStrokeWidth(const CamAperture& ap) const
    {
        if ((ap.shape == QLatin1String("Circle") ||
             ap.shape == QLatin1String("Polygon")) &&
            !ap.params.empty())
            return ap.params[0];
        if ((ap.shape == QLatin1String("Rect") ||
             ap.shape == QLatin1String("Obround")) &&
            ap.params.size() >= 2)
            return std::min(ap.params[0], ap.params[1]);
        if (ap.shape == QLatin1String("Macro")) {
            BBox2d box;
            for (const auto& ring : macroRings(ap.macro))
                for (const Vec2d& p : ring)
                    box.expand(p);
            if (box.isValid())
                return std::min(box.width(), box.height());
        }
        return -1.0;
    }

    // Which entities LEAVE copper on this layer. Ownership of the document layer
    // is the first answer, but a board's copper is not one entity per layer:
    //  - a pad on the multi-layer code 74 (`pcb.layer`) is copper on EVERY copper
    //    layer the board uses — a through pad has one entity, two images;
    //  - a via is copper on every layer its span joins (`pcb.via_layers`, "1-32"),
    //    not only on the one it is drawn from.
    // Measured on S5M0PCBA1 (PCB-EXPORT-PAD, issue #19): 63 through pads and 113
    // vias were reaching neither copper layer, i.e. 4 pt of ink the export could
    // never carry. This is the DRC's own rule (pcb/Drc.cpp `layerSetFor`), applied
    // to the CAM side; the document stays one entity per physical object.
    bool producesOnThisLayer(const Entity& e) const
    {
        if (e.layerId() == m_layer.id)
            return true;
        if (!pcb::isCopperLayer(m_layerCode))
            return false;
        if (e.extra().value(QLatin1String("pcb.layer")).toInt(0) == 74)
            return true;
        if (e.extra().value(QLatin1String("pcb.role")).toString() != QLatin1String("via"))
            return false;
        const QStringList span =
            e.extra().value(QLatin1String("pcb.via_layers")).toString().split(QLatin1Char('-'));
        if (span.size() != 2)
            return false;
        const int a = span[0].toInt(), b = span[1].toInt();
        if (m_layerCode < std::min(a, b) || m_layerCode > std::max(a, b))
            return false;
        // The board's OWN copper layers only: a 1-32 via on a two-layer board is
        // measured on 1 and 32, not on the 30 layers between that carry no copper.
        return std::find(m_boardCopper.begin(), m_boardCopper.end(), m_layerCode) !=
               m_boardCopper.end();
    }

    // ---- entity writers ----------------------------------------------------
    void writeEntity(const Entity& e)
    {
        const bool dark =
            e.extra().value(QLatin1String("gpol")).toString() != QLatin1String("C");
        const int dcodeTag = e.extra().contains(QLatin1String("dcode"))
                                 ? e.extra().value(QLatin1String("dcode")).toInt(-1)
                                 : -1;

        if (const auto* pl = dynamic_cast<const PolylineEntity*>(&e)) {
            const QString role = e.extra().value(QLatin1String("pcb.role")).toString();
            // A pour polyline is an AREA, written (with its cut-outs) by
            // writePourRegions() before the rest of the layer — never a stroke.
            if (isPourRole(role))
                return;
            // A pad and a fill are closed AREAS too (issue #19): stroking them
            // with a zero-size aperture drew a hairline outline instead of copper.
            if (isFilledStrokeRole(role)) {
                writeFilledArea(*pl, dark);
                return;
            }
            writeStroke(pl->vertices(), pl->isClosed(), pl->width(), dark, dcodeTag);
            return;
        }
        if (const auto* ins = dynamic_cast<const InsertEntity*>(&e)) {
            writeInsert(*ins, dark, dcodeTag);
            return;
        }
        if (const auto* h = dynamic_cast<const HatchEntity*>(&e)) {
            writeRegion(*h, dark, e.id());
            return;
        }
        if (const auto* ln = dynamic_cast<const LineEntity*>(&e)) {
            writeStroke({{ln->p1(), 0.0}, {ln->p2(), 0.0}}, false, 0.0, dark, dcodeTag);
            return;
        }
        if (const auto* arc = dynamic_cast<const ArcEntity*>(&e)) {
            writeArc(*arc, dark, dcodeTag);
            return;
        }
        if (const auto* c = dynamic_cast<const CircleEntity*>(&e)) {
            writeCircle(*c, dark, dcodeTag);
            return;
        }
        warn(QStringLiteral("entity #%1 (%2) has no Gerber image — skipped")
                 .arg(e.id())
                 .arg(QLatin1String(e.typeName())));
        ++m_res.skipped;
    }

    int traceAperture(double width, int dcodeTag)
    {
        if (width < 0)
            width = 0;
        if (dcodeTag >= 0) {
            const CamAperture ap = camAperture(dcodeTag);
            if (ap.valid) {
                const double expected = camStrokeWidth(ap);
                if (expected >= 0 && std::fabs(expected - width) < kParamTol) {
                    const int d = registerCam(ap);
                    if (d >= 0)
                        return d;
                }
            }
        }
        if (width < kParamTol)
            warn(QStringLiteral("zero-width stroke(s) exported with a zero-size "
                                "aperture (no width information)"));
        return registerStd('C', {width}, 0.0);
    }

    void writeStroke(const std::vector<PolyVertex>& vs, bool closed, double width,
                     bool dark, int dcodeTag)
    {
        if (vs.size() < 2) {
            ++m_res.skipped;
            return;
        }
        const int d = traceAperture(width, dcodeTag);
        setDark(dark);
        setAperture(d);
        m_body << xy(vs[0].pos) + QStringLiteral("D02*");
        const size_t n = vs.size();
        const size_t segCount = closed ? n : n - 1;
        for (size_t i = 0; i < segCount; ++i) {
            const PolyVertex& a = vs[i];
            const Vec2d b = vs[(i + 1) % n].pos;
            if (nearZero(a.bulge, 1e-12) || nearEqual(a.pos, b, 1e-12)) {
                setInterp(1);
                m_body << xy(b) + QStringLiteral("D01*");
                continue;
            }
            // bulge = tan(sweep/4); center on the perpendicular bisector of
            // the chord, (d/2)/tan(sweep/2) to the LEFT of travel (signed).
            const double sweep = 4.0 * std::atan(a.bulge);
            const Vec2d chord = b - a.pos;
            const Vec2d mid = (a.pos + b) * 0.5;
            const double off = chord.length() * 0.5 / std::tan(sweep * 0.5);
            const Vec2d center = mid + chord.normalized().perp() * off;
            setInterp(sweep < 0 ? 2 : 3);
            m_body << xy(b) + ij(center - a.pos) + QStringLiteral("D01*");
        }
        ++m_res.entities;
    }

    void writeArc(const ArcEntity& arc, bool dark, int dcodeTag)
    {
        const double sweep = arc.sweep();
        if (sweep >= 2.0 * M_PI - kAngTol) { // stored full circle
            const int d = traceAperture(0.0, dcodeTag);
            setDark(dark);
            setAperture(d);
            const Vec2d start = arc.center() + Vec2d{arc.radius(), 0.0};
            m_body << xy(start) + QStringLiteral("D02*");
            setInterp(3);
            m_body << xy(start) + ij(arc.center() - start) + QStringLiteral("D01*");
            ++m_res.entities;
            return;
        }
        // Split arcs over 180 degrees for numerically friendly bulges.
        std::vector<PolyVertex> vs;
        const int pieces = sweep > M_PI ? 2 : 1;
        const double step = sweep / pieces;
        for (int k = 0; k < pieces; ++k)
            vs.push_back({arc.center() +
                              Vec2d::polar(arc.radius(), arc.startAngle() + k * step),
                          std::tan(step / 4.0)});
        vs.push_back({arc.endPoint(), 0.0});
        writeStroke(vs, false, 0.0, dark, dcodeTag);
    }

    // A full circle drawn as a FILLED disk: one G36 region whose only contour is
    // a 360-degree arc. Used by a round pad, a via, a plated drill hit — and by a
    // mask opening (PCB-IMPORT-PASTE), which has no entity of its own.
    void writeFilledDisc(const Vec2d& centre, double radius)
    {
        const Vec2d start = centre + Vec2d{radius, 0.0};
        m_body << QStringLiteral("G36*");
        m_body << xy(start) + QStringLiteral("D02*");
        forceInterp(3);
        m_body << xy(start) + ij(centre - start) + QStringLiteral("D01*");
        m_body << QStringLiteral("G37*");
        ++m_res.entities;
    }

    void writeCircle(const CircleEntity& c, bool dark, int dcodeTag)
    {
        const Vec2d start = c.center() + Vec2d{c.radius(), 0.0};
        // A circle that is COPPER — a drill hit (tagged "plated" by the Excellon
        // importer), a round pad, a via — is a FILLED disk, exported as a
        // full-circle region (the same image the reference flash gives it).
        // PCB-EXPORT-PAD: a via used to leave as a zero-aperture arc, i.e. as
        // nothing at all, and a round pad as its own hairline.
        if (isFilledCircleRole(c, c.extra().value(QLatin1String("pcb.role")).toString())) {
            setDark(dark);
            writeFilledDisc(c.center(), c.radius());
            return;
        }
        const int d = traceAperture(0.0, dcodeTag);
        setDark(dark);
        setAperture(d);
        m_body << xy(start) + QStringLiteral("D02*");
        setInterp(3);
        m_body << xy(start) + ij(c.center() - start) + QStringLiteral("D01*");
        ++m_res.entities;
    }

    void writeInsert(const InsertEntity& ins, bool dark, int dcodeTag)
    {
        // Fold the negative-uniform case (S(-s,-s) == R(180) * S(s,s)).
        double sx = ins.scale, sy = ins.effScaleY(), rot = ins.rotation;
        if (sx < 0 && sy < 0 && nearEqual(sx, sy, 1e-9)) {
            sx = -sx;
            sy = -sy;
            rot += M_PI;
        }
        const bool uniform = sx > 1e-12 && nearEqual(sx, sy, 1e-9);

        int d = -1;
        QString why;
        if (dcodeTag >= 0) {
            const CamAperture ap = camAperture(dcodeTag);
            if (!ap.valid)
                why = QStringLiteral("no aperture table entry for D%1").arg(dcodeTag);
            else if (!uniform)
                why = QStringLiteral("non-uniform insert transform");
            else
                d = transformedStd(ap, sx, rot, why);
        } else {
            why = QStringLiteral("block '%1' has no aperture metadata")
                      .arg(ins.blockName);
        }
        if (d < 0)
            d = outlineForInsert(ins, why);
        if (d < 0) {
            ++m_res.skipped;
            return;
        }
        setDark(dark);
        setAperture(d);
        m_body << xy(ins.position) + QStringLiteral("D03*");
        ++m_res.entities;
    }

    // The original aperture with a uniform scale + rotation folded into the
    // standard template parameters, where the template can express it.
    int transformedStd(const CamAperture& ap, double s, double rot, QString& why)
    {
        if (ap.shape == QLatin1String("Circle") && ap.params.size() >= 1)
            return registerStd('C', {ap.params[0] * s}, ap.hole * s);
        if ((ap.shape == QLatin1String("Rect") ||
             ap.shape == QLatin1String("Obround")) &&
            ap.params.size() >= 2) {
            const char kind = ap.shape == QLatin1String("Rect") ? 'R' : 'O';
            const double m = std::remainder(rot, M_PI);
            if (nearZero(m, kAngTol))
                return registerStd(kind, {ap.params[0] * s, ap.params[1] * s},
                                   ap.hole * s);
            if (nearZero(std::fabs(m) - M_PI_2, kAngTol))
                return registerStd(kind, {ap.params[1] * s, ap.params[0] * s},
                                   ap.hole * s);
            why = QStringLiteral("rect/obround pad rotated off-axis");
            return -1;
        }
        if (ap.shape == QLatin1String("Polygon") && ap.params.size() >= 3)
            return registerStd('P',
                               {ap.params[0] * s, ap.params[1],
                                ap.params[2] + rot * 180.0 / M_PI},
                               ap.hole * s);
        if (ap.shape == QLatin1String("Macro")) {
            if (nearEqual(s, 1.0, 1e-9) &&
                nearZero(std::remainder(rot, 2.0 * M_PI), kAngTol)) {
                const int d = registerCam(ap);
                if (d >= 0)
                    return d;
                why = QStringLiteral("macro '%1' body not available "
                                     "(document saved before G3?)")
                          .arg(ap.macro);
                return -1;
            }
            why = QStringLiteral("macro pad flashed with scale/rotation");
            return -1;
        }
        why = QStringLiteral("unrecognized aperture shape '%1'").arg(ap.shape);
        return -1;
    }

    int outlineForInsert(const InsertEntity& ins, const QString& why)
    {
        const BlockDef* def = m_doc.blockByName(ins.blockName);
        if (!def) {
            warn(QStringLiteral("insert of missing block '%1' skipped")
                     .arg(ins.blockName));
            return -1;
        }
        const Xform2d xf = ins.insertXform(def->basePoint);
        std::vector<std::vector<Vec2d>> rings;
        int ignored = 0;
        for (const auto& sub : def->entities) {
            const auto* h = dynamic_cast<const HatchEntity*>(sub.get());
            if (!h) {
                ++ignored;
                continue;
            }
            for (const auto& ring : h->rings) {
                if (ring.size() < 3)
                    continue;
                std::vector<Vec2d> r;
                r.reserve(ring.size());
                for (const Vec2d& p : ring)
                    r.push_back(xf.apply(p) - ins.position);
                rings.push_back(std::move(r));
            }
        }
        if (ignored)
            warn(QStringLiteral("block '%1': %2 non-filled entity(ies) ignored in "
                                "the flash outline")
                     .arg(ins.blockName)
                     .arg(ignored));
        if (rings.empty()) {
            warn(QStringLiteral("flash of block '%1' has no filled contour — "
                                "skipped (%2)")
                     .arg(ins.blockName, why));
            return -1;
        }
        return registerOutline(rings, why);
    }

    void writeRegion(const HatchEntity& h, bool dark, EntityId id)
    {
        if (h.pattern != QLatin1String("SOLID")) {
            warn(QStringLiteral("hatch #%1 (pattern %2) is not a solid fill — "
                                "skipped")
                     .arg(id)
                     .arg(h.pattern));
            ++m_res.skipped;
            return;
        }
        std::vector<const std::vector<Vec2d>*> rings;
        for (const auto& ring : h.rings)
            if (ring.size() >= 3)
                rings.push_back(&ring);
        if (rings.empty()) {
            warn(QStringLiteral("hatch #%1 has no usable contour — skipped").arg(id));
            ++m_res.skipped;
            return;
        }
        setDark(dark);
        m_body << QStringLiteral("G36*");
        forceInterp(1);
        for (const auto* ring : rings) {
            m_body << xy((*ring)[0]) + QStringLiteral("D02*");
            for (size_t k = 1; k < ring->size(); ++k)
                m_body << xy((*ring)[k]) + QStringLiteral("D01*");
            m_body << xy((*ring)[0]) + QStringLiteral("D01*"); // close the contour
        }
        m_body << QStringLiteral("G37*");
        ++m_res.entities;
    }

    // A closed ring, filled (G36/G37) — the ONE way an area reaches the file.
    void writeFilledRing(const std::vector<Vec2d>& ring)
    {
        m_body << QStringLiteral("G36*");
        writeRing(ring);
        m_body << QStringLiteral("G37*");
        ++m_res.entities;
    }

    // A pad or a fill: one closed contour, filled (G36/G37). The reader draws
    // every pad shape as an explicit outline — 4 corners for a rect, 8 for an
    // octagon, 34 for a stadium — so the polygon IS the pad, and `padGeometry`
    // (the DRC's and the commands' own function) hands the same points back.
    void writeFilledArea(const PolylineEntity& pl, bool dark)
    {
        const std::vector<Vec2d> ring = ringOf(pl);
        if (ring.size() < 3) {
            warn(QStringLiteral("pad/fill #%1 has fewer than 3 points — skipped")
                     .arg(pl.id()));
            ++m_res.skipped;
            return;
        }
        setDark(dark);
        writeFilledRing(ring);
    }

    // ---- pad mask openings (PCB-IMPORT-PASTE, t_20b36d33) --------------------
    // A .PcbDoc stores no paste and no solder-mask object: Altium DERIVES both
    // from the pad, as `pad size + 2 x expansion`, same shape and rotation. The
    // reader resolves the expansion per pad from the file's own fields (Pads6
    // sub-record 5 offsets 86/90/101/102, cross-read with KiCad 9's APAD6) and
    // from the board's own rules (Rules6 PasteMaskExpansion / SolderMaskExpansion,
    // 0mil and 4mil on S5M0PCBA1), then carries the result on the pad as
    // `pcb.mask.paste` / `pcb.mask.solder` (mm, or "none").
    //
    // The opening is written HERE, as a PROJECTION of the pads — the same decision
    // PCB-EXPORT-PAD took for a through pad's copper on every copper layer, and
    // for the same reason: derived geometry must not be able to disagree with the
    // pad it comes from. Measured, not argued: materializing the openings as
    // entities left those of a REPOSITIONed part behind, and the round-trip case
    // that re-reads a written board caught the two documents diverging.
    //
    // The counts this projection has to reproduce are the kit's own Gerbers
    // (2026-11-30): S5M0PCBA1 114 = .GTP, 18 = .GBP, 184 = .GTS, 87 = .GBS ;
    // S5M0PCBB1 88 / 83 / 140 / 135.
    static bool isMaskLayerCode(int code) { return code >= 35 && code <= 38; }

    // Which pad layer codes take an opening on this mask layer. PASTE belongs to
    // a pad PLACED ON A SIDE: the 69 pads on the multi-layer code 74 of
    // S5M0PCBA1 produce no paste flash. A SOLDER opening covers a side AND every
    // through pad, which is why .GTS carries 184 flashes for 115 top pads + 69.
    static bool maskTakesPad(int maskCode, int padLayer)
    {
        if (maskCode == 35)
            return padLayer == 1;
        if (maskCode == 36)
            return padLayer == 32;
        if (maskCode == 37)
            return padLayer == 1 || padLayer == 74;
        return padLayer == 32 || padLayer == 74;
    }

    void writeMaskOpenings()
    {
        if (!isMaskLayerCode(m_layerCode))
            return;
        const char* family = m_layerCode <= 36 ? "paste" : "solder";
        const QString key = QStringLiteral("pcb.mask.") + QLatin1String(family);
        for (const EntityId id : m_doc.drawOrder()) {
            const Entity* e = m_doc.entity(id);
            if (!e)
                continue;
            if (e->extra().value(QLatin1String("pcb.role")).toString() != QLatin1String("pad"))
                continue;
            const QString stated = e->extra().value(key).toString();
            if (stated.isEmpty() || stated == QLatin1String("none"))
                continue;
            bool ok = false;
            const double expansion = stated.toDouble(&ok);
            if (!ok) {
                warn(QStringLiteral("pad #%1 states `%2 = %3`, which is not a length — no opening "
                                    "is drawn for it on '%4'")
                         .arg(id)
                         .arg(key, stated, m_layer.name));
                ++m_res.skipped;
                continue;
            }
            pcb::PadFrame frame;
            if (!pcb::padFrame(*e, frame)) {
                warn(QStringLiteral("pad #%1 has an outline this reader does not know — its %2 "
                                    "opening is not drawn on '%3'")
                         .arg(id)
                         .arg(QLatin1String(family), m_layer.name));
                ++m_res.skipped;
                continue;
            }
            if (!maskTakesPad(m_layerCode, frame.altiumLayer))
                continue;
            const pcb::PadSize grown{frame.size.w + 2.0 * expansion,
                                     frame.size.h + 2.0 * expansion};
            if (grown.w <= 0.0 || grown.h <= 0.0)
                continue; // the pad's own manual expansion cancels the opening
            const pcb::PadGeometry g =
                pcb::padGeometry(frame.centre, grown, frame.rotation, frame.shape);
            setDark(true);
            if (g.circle)
                writeFilledDisc(g.centre, g.radius);
            else
                writeFilledRing(g.outline);
        }
    }

    // ---- pour polyline regions (pcb.role region / region_hole) --------------
    // One pass over the layer BEFORE anything is written: an island is a
    // `region`, a cut-out is a `region_hole` — and it belongs to the island
    // CONTAINING it, never to the one before it (the file lists a zone's islands
    // first, its holes after).
    void indexPourRegions()
    {
        std::vector<const PolylineEntity*> islands;
        std::vector<const PolylineEntity*> holes;
        for (const EntityId id : m_doc.drawOrder()) {
            const Entity* e = m_doc.entity(id);
            if (!e || e->layerId() != m_layer.id)
                continue;
            const auto* pl = dynamic_cast<const PolylineEntity*>(e);
            if (!pl)
                continue;
            const QString role = e->extra().value(QLatin1String("pcb.role")).toString();
            if (role == QLatin1String("region"))
                islands.push_back(pl);
            else if (role == QLatin1String("region_hole"))
                holes.push_back(pl);
        }
        if (islands.empty() && holes.empty())
            return;
        for (const PolylineEntity* isl : islands) {
            PourIsland p;
            p.id = isl->id();
            p.dark = isl->extra().value(QLatin1String("gpol")).toString() != QLatin1String("C");
            p.rings.push_back(ringOf(*isl));
            for (const Vec2d& v : p.rings.front())
                p.box.expand(v);
            m_pour.push_back(std::move(p));
        }
        int orphans = 0;
        for (const PolylineEntity* h : holes) {
            const std::vector<Vec2d> ring = ringOf(*h);
            int owner = -1;
            if (ring.size() >= 3) {
                const Vec2d& probe = ring.front();
                for (size_t i = 0; i < m_pour.size() && owner < 0; ++i) {
                    if (!m_pour[i].box.contains(probe))
                        continue;
                    if (ringContains(m_pour[i].rings.front(), probe))
                        owner = int(i);
                }
            }
            if (owner < 0) {
                ++orphans;
                ++m_res.skipped;
                continue;
            }
            m_pour[size_t(owner)].rings.push_back(ring);
        }
        if (orphans)
            warn(QStringLiteral("%1 pour cut-out(s) (region_hole) lie inside no "
                                "island of this layer — not written (a cut-out with "
                                "nothing to cut is not copper)")
                     .arg(orphans));
    }

    // The fill is BACKGROUND copper and is written first, exactly as the Altium
    // Gerber this board comes from writes it: %LPD islands, then their cut-outs
    // in %LPC, then the rest of the layer on top. Two measured reasons, not a
    // preference:
    //  - a cut-out must cut the POUR only. Written at the pour's own place in
    //    the paint order (Regions6 is read after the tracks and pads), a %LPC
    //    cut-out would erase the copper it exists to clear a way around;
    //  - nesting the holes as inner contours of one G36/G37 block is what the
    //    RS-274X spec allows, but gerbv fills such a block solid — measured on
    //    S5M0PCBA1: 171 holes drawn over, the layer came out 100 % ink.
    void writePourRegions()
    {
        const auto hasHoles = [](const PourIsland& isl) { return isl.rings.size() > 1; };
        const auto island = [this](const PourIsland& isl) {
            if (isl.rings.front().size() < 3) {
                warn(QStringLiteral("pour island #%1 has fewer than 3 points — "
                                    "skipped")
                         .arg(isl.id));
                ++m_res.skipped;
                return;
            }
            setDark(isl.dark);
            m_body << QStringLiteral("G36*");
            writeRing(isl.rings.front());
            m_body << QStringLiteral("G37*");
            ++m_res.entities;
        };
        // 1. the pours that carry cut-outs, 2. every cut-out, 3. the pours that
        // carry none. This is the order the Altium Gerber of this board uses, and
        // the only one that gives each hole the copper it belongs to: a %LPC
        // cut-out clears EVERYTHING drawn before it, so a hole of the ground
        // plane would eat the small islands of other zones if those came first
        // (measured on S5M0PCBA1's bottom layer: 22512 px of thin fingers lost).
        for (const PourIsland& isl : m_pour)
            if (hasHoles(isl))
                island(isl);
        for (const PourIsland& isl : m_pour) {
            for (size_t k = 1; k < isl.rings.size(); ++k) {
                if (isl.rings[k].size() < 3)
                    continue;
                setDark(!isl.dark);
                m_body << QStringLiteral("G36*");
                writeRing(isl.rings[k]);
                m_body << QStringLiteral("G37*");
            }
        }
        for (const PourIsland& isl : m_pour)
            if (!hasHoles(isl))
                island(isl);
        if (!m_pour.empty())
            setDark(true); // leave the modal polarity where a fresh file starts
    }

    // One region contour: first point D02, the rest D01, then back to the start.
    // Straight segments only — a pour's boundary is the ring the file states.
    void writeRing(const std::vector<Vec2d>& ring)
    {
        if (ring.size() < 3)
            return;
        forceInterp(1);
        m_body << xy(ring[0]) + QStringLiteral("D02*");
        for (size_t k = 1; k < ring.size(); ++k)
            m_body << xy(ring[k]) + QStringLiteral("D01*");
        m_body << xy(ring[0]) + QStringLiteral("D01*"); // close the contour
    }

    // ---- data ---------------------------------------------------------------
    const Document& m_doc;
    const Layer& m_layer;
    QJsonObject m_camAps;
    QJsonObject m_camMacros;

    GerberExportResult m_res;
    QSet<QString> m_warned;
    QString m_rangeError;

    QMap<QString, int> m_dcodeByKey;
    QStringList m_adLines;
    QStringList m_amBlocks;
    QSet<QString> m_macroNames;
    int m_nextDcode = 10;
    int m_outlineSeq = 0;

    // Pour polylines of this layer (PCB-EXPORT-POUR): islands in draw order,
    // each with the holes it contains.
    struct PourIsland {
        EntityId id = 0;
        bool dark = true;
        BBox2d box;
        std::vector<std::vector<Vec2d>> rings; // island first, then its holes
    };
    std::vector<PourIsland> m_pour;

    // PCB-EXPORT-PAD: the Altium code of this document layer (0 when the name is
    // not a board layer) and the board's own copper codes — the two things that
    // say whether a multi-layer pad or a via's span reaches this layer.
    int m_layerCode = 0;
    std::vector<int> m_boardCopper;

    QStringList m_body;
    int m_curAp = 0;     // no aperture selected yet
    bool m_dark = true;  // %LPD is the initial state
    int m_interp = 1;    // the header always emits G01
};

} // namespace

GerberExportResult writeGerberLayer(const Document& doc, const QString& layerName,
                                    QByteArray& out)
{
    for (const Layer& l : doc.layers())
        if (l.name == layerName) {
            LayerWriter writer(doc, l);
            return writer.run(out);
        }
    GerberExportResult res;
    res.error = QStringLiteral("no layer named '%1'").arg(layerName);
    return res;
}

GerberExportResult exportGerberLayer(const Document& doc, const QString& layerName,
                                     const QString& path)
{
    QByteArray bytes;
    GerberExportResult res = writeGerberLayer(doc, layerName, bytes);
    if (!res.ok)
        return res;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.ok = false;
        res.error = QStringLiteral("cannot write '%1'").arg(path);
        return res;
    }
    if (f.write(bytes) != bytes.size()) {
        res.ok = false;
        res.error = QStringLiteral("short write to '%1'").arg(path);
    }
    return res;
}

} // namespace viki
