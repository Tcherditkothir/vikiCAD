#include "sch/TitleBlock.h"

#include <algorithm>
#include <vector>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"

namespace viki {
namespace sch {
namespace {

std::vector<PolyVertex> toVertices(const std::vector<Vec2d>& pts)
{
    std::vector<PolyVertex> out;
    out.reserve(pts.size());
    for (const Vec2d& p : pts)
        out.push_back(PolyVertex{p, 0.0});
    return out;
}

void addStroke(Document& doc, const std::vector<Vec2d>& pts, double width)
{
    auto poly = std::make_unique<PolylineEntity>(toVertices(pts), false);
    poly->setWidth(width);
    poly->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("sheetframe"));
    doc.addEntity(std::move(poly));
}

// A field box: label + value on one line, tagged with the field name so the
// value can be read back from the drawing (and so an export shows exactly what
// the document says).
void addField(Document& doc, const QString& field, const QString& label, const QString& value,
              const Vec2d& at, double height)
{
    if (value.isEmpty())
        return;
    auto t = std::make_unique<TextEntity>(at, height, 0.0,
                                          QStringLiteral("%1: %2").arg(label, value));
    t->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("titlefield"));
    t->setExtraValue(QStringLiteral("sch.field"), field);
    t->setExtraValue(QStringLiteral("sch.value"), value);
    doc.addEntity(std::move(t));
}

// Bounding box of the frame strokes already in the document (S1's page frame).
bool drawnFrame(Document& doc, double* w, double* h)
{
    double minX = 0, minY = 0, maxX = 0, maxY = 0;
    bool any = false;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e || e->extra().value(QStringLiteral("sch.role")).toString()
                       != QLatin1String("sheetframe"))
            continue;
        if (const auto* poly = dynamic_cast<const PolylineEntity*>(e)) {
            for (const PolyVertex& v : poly->vertices()) {
                if (!any) {
                    minX = maxX = v.pos.x;
                    minY = maxY = v.pos.y;
                    any = true;
                }
                minX = std::min(minX, v.pos.x);
                maxX = std::max(maxX, v.pos.x);
                minY = std::min(minY, v.pos.y);
                maxY = std::max(maxY, v.pos.y);
            }
        } else if (const auto* t = dynamic_cast<const TextEntity*>(e)) {
            if (!any) {
                minX = maxX = t->position().x;
                minY = maxY = t->position().y;
                any = true;
            }
            maxX = std::max(maxX, t->position().x);
            maxY = std::max(maxY, t->position().y);
        }
    }
    if (!any || maxX - minX < 1.0 || maxY - minY < 1.0)
        return false;
    *w = maxX - minX;
    *h = maxY - minY;
    return true;
}

void eraseFrame(Document& doc)
{
    std::vector<EntityId> doomed;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString role = e->extra().value(QStringLiteral("sch.role")).toString();
        if (role == QLatin1String("sheetframe") || role == QLatin1String("titlefield"))
            doomed.push_back(id);
    }
    for (const EntityId id : doomed)
        doc.removeEntity(id);
}

} // namespace

TitleBlockResult rebuildSheetFrame(Document& doc)
{
    TitleBlockResult res;
    const SheetInfo info = doc.sheetInfo();

    double w = info.pageW, h = info.pageH;
    if (w <= 0.0 || h <= 0.0) {
        if (!drawnFrame(doc, &w, &h)) {
            res.error = QStringLiteral("no page size: give one with SHEETINFO page=<w>x<h> "
                                       "(a .SchDoc import supplies it)");
            return res;
        }
    }
    res.pageW = w;
    res.pageH = h;

    eraseFrame(doc);

    // Outer frame on the page rectangle, inner frame inset by the margin.
    const double m = kFrameMargin;
    addStroke(doc, {Vec2d{0, 0}, Vec2d{w, 0}, Vec2d{w, h}, Vec2d{0, h}, Vec2d{0, 0}}, 0.25);
    ++res.strokes;
    addStroke(doc, {Vec2d{m, m}, Vec2d{w - m, m}, Vec2d{w - m, h - m}, Vec2d{m, h - m},
                    Vec2d{m, m}},
              0.15);
    ++res.strokes;

    // Title block in the bottom-right corner of the inner frame.
    const double bx = w - m - kTitleBlockW;
    const double by = m;
    const double bw = kTitleBlockW;
    const double bh = kTitleBlockH;
    const double top = by + bh;
    addStroke(doc, {Vec2d{bx, by}, Vec2d{bx + bw, by}, Vec2d{bx + bw, top}, Vec2d{bx, top},
                    Vec2d{bx, by}},
              0.2);
    ++res.strokes;

    // Rows: title band (13 mm), then three 5 mm rows.
    const double r1 = top - 13.0;
    const double r2 = r1 - 5.0;
    const double r3 = r2 - 5.0;
    addStroke(doc, {Vec2d{bx, r1}, Vec2d{bx + bw, r1}}, 0.12);
    addStroke(doc, {Vec2d{bx, r2}, Vec2d{bx + bw, r2}}, 0.12);
    addStroke(doc, {Vec2d{bx, r3}, Vec2d{bx + bw, r3}}, 0.12);
    res.strokes += 3;
    // Vertical rule splitting the revision/sheet row and the date/author row.
    const double vx = bx + 55.0;
    addStroke(doc, {Vec2d{vx, r3}, Vec2d{vx, r1}}, 0.12);
    ++res.strokes;

    addField(doc, QStringLiteral("title"), QStringLiteral("Title"), info.title,
             Vec2d{bx + 2.0, top - 5.0}, 3.2);
    addField(doc, QStringLiteral("revision"), QStringLiteral("Rev"), info.revision,
             Vec2d{bx + 2.0, r1 - 4.0}, 1.8);
    addField(doc, QStringLiteral("sheet"), QStringLiteral("Sheet"), info.sheetOfTotal(),
             Vec2d{vx + 2.0, r1 - 4.0}, 1.8);
    addField(doc, QStringLiteral("date"), QStringLiteral("Date"), info.date,
             Vec2d{bx + 2.0, r2 - 4.0}, 1.8);
    addField(doc, QStringLiteral("author"), QStringLiteral("Author"), info.author,
             Vec2d{vx + 2.0, r2 - 4.0}, 1.8);
    addField(doc, QStringLiteral("company"), QStringLiteral("Org"), info.company,
             Vec2d{bx + 2.0, r3 - 3.6}, 1.6);
    addField(doc, QStringLiteral("comment"), QStringLiteral("Note"), info.comment,
             Vec2d{vx + 2.0, r3 - 3.6}, 1.6);
    // addField skips empty values; count what actually landed.
    res.texts = 0;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (e && e->extra().value(QStringLiteral("sch.role")).toString()
                     == QLatin1String("titlefield"))
            ++res.texts;
    }

    res.ok = true;
    return res;
}

QStringList sheetFrameFields(const Document& doc)
{
    QStringList out;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QJsonObject& x = e->extra();
        if (x.value(QStringLiteral("sch.role")).toString() != QLatin1String("titlefield"))
            continue;
        out << QStringLiteral("%1=%2")
                   .arg(x.value(QStringLiteral("sch.field")).toString(),
                        x.value(QStringLiteral("sch.value")).toString());
    }
    return out;
}

} // namespace sch
} // namespace viki
