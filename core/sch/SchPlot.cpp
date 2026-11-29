#include "SchPlot.h"

#include <cmath>

#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QPageSize>
#include <QPainter>
#include <QPainterPath>
#include <QPdfWriter>
#include <QTextStream>

#include "doc/Layer.h"
#include "io/DxfExporter.h"
#include "render/Primitives.h"

namespace viki {
namespace sch {
namespace {

constexpr double kMarginMm = 10.0;
constexpr double kCharAspect = 0.62; // same approximation TextEntity uses for metrics

// Said once per plot, in `warnings`, when the process cannot rasterise text.
const QString kNoFontWarning = QStringLiteral(
    "texts are not drawn: this process has no QGuiApplication (no font database)");

bool layerPrints(const Document& doc, EntityId id)
{
    const Entity* e = doc.entity(id);
    if (!e)
        return false;
    const Layer* layer = doc.layer(e->layerId());
    if (!layer)
        return true;
    return layer->visible && layer->printable;
}

// Everything a plot needs, gathered once: the page box, and the primitive list
// of every printable entity.
struct Sheet {
    BBox2d box;
    PrimitiveList prims;
    int entities = 0;
    int skipped = 0;
    QStringList warnings;
};

Sheet gather(const Document& doc, double margin)
{
    Sheet s;
    s.box = plotPageBox(doc, margin);
    RenderContext ctx;
    ctx.doc = &doc;
    ctx.chordTolerance = 0.05;
    ctx.pixelSize = 0.05;
    ctx.viewBox = s.box;
    ctx.resolvedColor = 0x000000;
    for (const EntityId id : doc.drawOrder()) {
        if (!layerPrints(doc, id)) {
            ++s.skipped;
            continue;
        }
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        ++s.entities;
        e->buildPrimitives(ctx, s.prims);
    }
    return s;
}

QString num(double v)
{
    QString t = QString::number(v, 'f', 4);
    while (t.contains(QLatin1Char('.')) && (t.endsWith(QLatin1Char('0'))))
        t.chop(1);
    if (t.endsWith(QLatin1Char('.')))
        t.chop(1);
    return t;
}

QString xmlEscape(const QString& in)
{
    QString out = in;
    out.replace(QLatin1Char('&'), QLatin1String("&amp;"));
    out.replace(QLatin1Char('<'), QLatin1String("&lt;"));
    out.replace(QLatin1Char('>'), QLatin1String("&gt;"));
    out.replace(QLatin1Char('"'), QLatin1String("&quot;"));
    return out;
}

double textWidth(const TextPrimitive& t)
{
    return double(t.text.size()) * t.height * kCharAspect;
}

} // namespace

BBox2d plotPageBox(const Document& doc, double marginMm)
{
    BBox2d b = doc.extents();
    if (!b.isValid())
        return BBox2d(Vec2d{0.0, 0.0}, Vec2d{2.0 * marginMm, 2.0 * marginMm});
    return b.inflated(marginMm);
}

SchPlotResult plotSchToSvg(const Document& doc, const QString& path)
{
    SchPlotResult res;
    res.format = QStringLiteral("svg");
    res.path = path;
    const Sheet s = gather(doc, kMarginMm);
    res.widthMm = s.box.width();
    res.heightMm = s.box.height();
    res.entities = s.entities;
    res.skipped = s.skipped;
    res.warnings = s.warnings;
    if (s.entities == 0) {
        res.error = QStringLiteral("nothing to plot: the document has no printable entity");
        return res;
    }

    // World (y up) -> page (y down): 1:1 mm, origin at the page's top-left.
    const auto px = [&](const Vec2d& p) { return p.x - s.box.min.x; };
    const auto py = [&](const Vec2d& p) { return s.box.height() - (p.y - s.box.min.y); };

    QStringList out;
    out << QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>");
    out << QStringLiteral("<svg xmlns=\"http://www.w3.org/2000/svg\" version=\"1.1\" "
                          "width=\"%1mm\" height=\"%2mm\" viewBox=\"0 0 %1 %2\">")
               .arg(num(s.box.width()), num(s.box.height()));
    out << QStringLiteral("<title>vikiCAD schematic</title>");
    out << QStringLiteral("<g fill=\"none\" stroke=\"#000000\" stroke-linecap=\"round\" "
                          "stroke-linejoin=\"round\" stroke-width=\"0.2\">");
    for (const StrokePrimitive& st : s.prims.strokes) {
        if (st.points.size() < 2)
            continue;
        QString d = QStringLiteral("M %1 %2").arg(num(px(st.points.front())), num(py(st.points.front())));
        for (size_t i = 1; i < st.points.size(); ++i)
            d += QStringLiteral(" L %1 %2").arg(num(px(st.points[i])), num(py(st.points[i])));
        if (st.closed)
            d += QStringLiteral(" Z");
        if (st.filled) {
            out << QStringLiteral("<path d=\"%1\" fill=\"#000000\" stroke=\"none\"/>").arg(d);
            continue;
        }
        if (st.width > 0.0)
            out << QStringLiteral("<path d=\"%1\" stroke-width=\"%2\"/>").arg(d, num(st.width));
        else
            out << QStringLiteral("<path d=\"%1\"/>").arg(d);
        ++res.strokes;
    }
    out << QStringLiteral("</g>");
    out << QStringLiteral("<g fill=\"#000000\" stroke=\"none\" "
                          "font-family=\"DejaVu Sans, Arial, Helvetica, sans-serif\">");
    for (const TextPrimitive& t : s.prims.texts) {
        if (t.text.isEmpty() || t.height <= 0.0)
            continue;
        double dx = 0.0;
        if (t.hAlign == TextHAlign::Center)
            dx = -textWidth(t) / 2.0;
        else if (t.hAlign == TextHAlign::Right)
            dx = -textWidth(t);
        const double deg = -t.rotation * 180.0 / M_PI;
        out << QStringLiteral("<text x=\"%1\" y=\"%2\" font-size=\"%3\" "
                              "transform=\"rotate(%4 %1 %2)\">%5</text>")
                   .arg(num(px(t.pos) + dx), num(py(t.pos)), num(t.height), num(deg),
                        xmlEscape(t.text));
        ++res.texts;
    }
    out << QStringLiteral("</g>");
    out << QStringLiteral("</svg>");

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        res.error = QStringLiteral("cannot write %1: %2").arg(path, f.errorString());
        return res;
    }
    QTextStream ts(&f);
    ts.setEncoding(QStringConverter::Utf8);
    for (const QString& line : out)
        ts << line << '\n';
    ts.flush();
    res.bytes = f.size();
    f.close();
    res.ok = true;
    return res;
}

SchPlotResult plotSchToPdf(const Document& doc, const QString& path)
{
    SchPlotResult res;
    res.format = QStringLiteral("pdf");
    res.path = path;
    const Sheet s = gather(doc, kMarginMm);
    res.widthMm = s.box.width();
    res.heightMm = s.box.height();
    res.entities = s.entities;
    res.skipped = s.skipped;
    res.warnings = s.warnings;
    if (s.entities == 0) {
        res.error = QStringLiteral("nothing to plot: the document has no printable entity");
        return res;
    }

    QPdfWriter writer(path);
    writer.setPageSize(QPageSize(QSizeF(s.box.width(), s.box.height()), QPageSize::Millimeter,
                                 QString(), QPageSize::ExactMatch));
    writer.setPageMargins(QMarginsF(0, 0, 0, 0));
    writer.setResolution(1200);
    writer.setTitle(QFileInfo(path).completeBaseName());

    QPainter painter;
    if (!painter.begin(&writer)) {
        res.error = QStringLiteral("cannot write %1").arg(path);
        return res;
    }
    painter.setRenderHint(QPainter::Antialiasing);
    const double dpm = writer.resolution() / 25.4;
    const auto toDots = [&](const Vec2d& p) {
        return QPointF((p.x - s.box.min.x) * dpm,
                       (s.box.height() - (p.y - s.box.min.y)) * dpm);
    };

    for (const StrokePrimitive& st : s.prims.strokes) {
        if (st.points.size() < 2)
            continue;
        QPainterPath qp(toDots(st.points.front()));
        for (size_t i = 1; i < st.points.size(); ++i)
            qp.lineTo(toDots(st.points[i]));
        if (st.closed)
            qp.closeSubpath();
        if (st.filled) {
            painter.fillPath(qp, Qt::black);
        } else if (st.width > 0.0) {
            painter.setPen(QPen(Qt::black, st.width * dpm, Qt::SolidLine, Qt::RoundCap,
                                Qt::RoundJoin));
            painter.drawPath(qp);
        } else {
            painter.setPen(QPen(Qt::black, 0.2 * dpm, Qt::SolidLine, Qt::RoundCap,
                                Qt::RoundJoin));
            painter.drawPath(qp);
        }
        ++res.strokes;
    }

    for (const TextPrimitive& t : s.prims.texts) {
        if (t.text.isEmpty() || t.height <= 0.0)
            continue;
        // Text needs the FONT DATABASE, and Qt aborts (qFatal) when a
        // QFontDatabase is touched without a QGuiApplication — a headless test
        // binary has none. A plot without labels is worth less than one with,
        // but it is worth more than a crash, and it says so in `warnings`.
        if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
            if (!res.warnings.contains(kNoFontWarning))
                res.warnings << kNoFontWarning;
            break;
        }
        QFont font(QStringLiteral("DejaVu Sans"));
        font.setPixelSize(std::max(1, int(std::lround(t.height * dpm))));
        painter.setFont(font);
        painter.setPen(QPen(Qt::black, 0.2 * dpm));
        painter.save();
        painter.translate(toDots(t.pos));
        painter.rotate(-t.rotation * 180.0 / M_PI);
        double dx = 0.0;
        const double tw = QFontMetricsF(font).horizontalAdvance(t.text);
        if (t.hAlign == TextHAlign::Center)
            dx = -tw / 2.0;
        else if (t.hAlign == TextHAlign::Right)
            dx = -tw;
        painter.drawText(QPointF(dx, 0), t.text);
        painter.restore();
        ++res.texts;
    }
    painter.end();

    QFile f(path);
    res.bytes = f.exists() ? f.size() : 0;
    if (res.bytes <= 0) {
        res.error = QStringLiteral("the PDF writer produced no byte at %1").arg(path);
        return res;
    }
    res.ok = true;
    return res;
}

SchPlotResult plotSchToDxf(const Document& doc, const QString& path)
{
    SchPlotResult res;
    res.format = QStringLiteral("dxf");
    res.path = path;
    const DxfExportResult r = exportDxf(doc, path);
    res.entities = r.exported;
    res.skipped = r.skipped;
    for (const QString& t : r.skippedTypes)
        res.warnings << QStringLiteral("skipped entities of type '%1'").arg(t);
    const BBox2d box = plotPageBox(doc, kMarginMm);
    res.widthMm = box.width();
    res.heightMm = box.height();
    QFile f(path);
    res.bytes = f.exists() ? f.size() : 0;
    if (!r.ok) {
        res.error = r.error;
        return res;
    }
    if (res.bytes <= 0) {
        res.error = QStringLiteral("the DXF exporter produced no byte at %1").arg(path);
        return res;
    }
    res.ok = true;
    return res;
}

SchPlotResult plotSch(const Document& doc, const QString& path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QLatin1String("svg"))
        return plotSchToSvg(doc, path);
    if (suffix == QLatin1String("pdf"))
        return plotSchToPdf(doc, path);
    if (suffix == QLatin1String("dxf"))
        return plotSchToDxf(doc, path);
    SchPlotResult res;
    res.path = path;
    res.format = suffix;
    res.error = QStringLiteral("unknown plot format '.%1' (svg, pdf, dxf)").arg(suffix);
    return res;
}

} // namespace sch
} // namespace viki
