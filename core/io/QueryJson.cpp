#include "QueryJson.h"

#include <map>

#include <QCryptographicHash>
#include <QJsonDocument>

#include <gp_Pnt.hxx>

#include "doc/StickyNote.h"
#include "solid/SolidEntity.h"
#include "solid/SolidMetrics.h"

namespace viki {
namespace queryjson {

QJsonObject entityJson(const Document& doc, EntityId id)
{
    const Entity* e = doc.entity(id);
    QJsonObject obj = e->toJson();
    obj[QStringLiteral("id")] = qint64(id);
    const BBox2d b = doc.entityBounds(*e);
    if (b.isValid())
        obj[QStringLiteral("bounds")] = QJsonArray{b.min.x, b.min.y, b.max.x, b.max.y};
    return obj;
}

QJsonArray entitiesJson(const Document& doc)
{
    QJsonArray out;
    for (const EntityId id : doc.drawOrder())
        out.append(entityJson(doc, id));
    return out;
}

QJsonArray layersJson(const Document& doc)
{
    QJsonArray out;
    for (const Layer& l : doc.layers()) {
        QJsonObject obj{
            {QStringLiteral("id"), qint64(l.id)},
            {QStringLiteral("name"), l.name},
            {QStringLiteral("color"),
             QStringLiteral("#%1").arg(l.rgb, 6, 16, QLatin1Char('0'))},
            {QStringLiteral("visible"), l.visible},
            {QStringLiteral("locked"), l.locked},
            {QStringLiteral("printable"), l.printable},
            {QStringLiteral("alpha"), l.alpha},
            {QStringLiteral("rank"), l.rank},
            {QStringLiteral("gerberRole"), l.gerberRole},
            {QStringLiteral("current"), l.id == doc.currentLayer()}};
        // CAM source tables (aperture/tool JSON) — only when present, so
        // ordinary documents keep their compact layer rows.
        if (!l.camMeta.isEmpty())
            obj[QStringLiteral("cam")] = l.camMeta;
        out.append(obj);
    }
    return out;
}

QJsonValue boundsJson(const Document& doc)
{
    const BBox2d b = doc.extents();
    return b.isValid() ? QJsonValue(QJsonArray{b.min.x, b.min.y, b.max.x, b.max.y})
                       : QJsonValue(QJsonArray{});
}

QJsonArray notesJson(const Document& doc)
{
    QJsonArray out;
    for (const EntityId id : doc.drawOrder()) {
        const auto* note = dynamic_cast<const StickyNoteEntity*>(doc.entity(id));
        if (!note)
            continue;
        QJsonObject obj{{QStringLiteral("id"), qint64(id)},
                        {QStringLiteral("text"), note->text},
                        {QStringLiteral("author"), note->author},
                        {QStringLiteral("created"), note->created},
                        {QStringLiteral("modified"), note->modified},
                        {QStringLiteral("anchor"),
                         QJsonArray{note->anchor.x, note->anchor.y}}};
        if (note->target != kInvalidEntityId)
            obj[QStringLiteral("target")] = qint64(note->target);
        out.append(obj);
    }
    return out;
}

QJsonArray blocksJson(const Document& doc)
{
    QJsonArray out;
    for (const auto& b : doc.blocks())
        out.append(QJsonObject{
            {QStringLiteral("id"), qint64(b->id)},
            {QStringLiteral("name"), b->name},
            {QStringLiteral("base"), QJsonArray{b->basePoint.x, b->basePoint.y}},
            {QStringLiteral("entityCount"), qint64(b->entities.size())}});
    return out;
}

QJsonArray layoutsJson(const Document& doc)
{
    QJsonArray out;
    for (const Layout& l : doc.layouts()) {
        QJsonArray vps;
        for (const Viewport& vp : l.viewports)
            vps.append(QJsonObject{{QStringLiteral("rect"),
                                    QJsonArray{vp.x, vp.y, vp.w, vp.h}},
                                   {QStringLiteral("center"),
                                    QJsonArray{vp.center.x, vp.center.y}},
                                   {QStringLiteral("scale"), vp.scale}});
        out.append(QJsonObject{{QStringLiteral("name"), l.name},
                               {QStringLiteral("paper"),
                                QJsonArray{l.paperW, l.paperH}},
                               {QStringLiteral("viewports"), vps}});
    }
    return out;
}

namespace {

QJsonArray xyz(const gp_Pnt& p)
{
    return QJsonArray{p.X(), p.Y(), p.Z()};
}

QJsonArray xyz(const gp_Dir& d)
{
    return QJsonArray{d.X(), d.Y(), d.Z()};
}

// One JSON entry per param-bearing feature node (extrude/hole/shell —
// the same nodes featureparams::list exposes), params flattened as
// name:number pairs. Sketch/BaseShape nodes carry nothing scalar and are
// skipped, so features[0] of a box+hole solid IS the hole.
QJsonArray featuresJson(const FeatureTree& tree)
{
    QJsonArray out;
    for (int i = 0; i < tree.count(); ++i) {
        const FeatureNode& n = tree.nodeAt(i);
        QJsonObject f{{QStringLiteral("node"), i}};
        switch (n.kind) {
        case FeatureKind::Extrude:
            f[QStringLiteral("kind")] = QStringLiteral("extrude");
            f[QStringLiteral("height")] = n.height;
            break;
        case FeatureKind::Hole:
            f[QStringLiteral("kind")] = QStringLiteral("hole");
            f[QStringLiteral("diameter")] = n.diameter;
            f[QStringLiteral("through")] = n.through;
            if (!n.through) // a through bore ignores its depth
                f[QStringLiteral("depth")] = n.depth;
            f[QStringLiteral("center")] =
                QJsonArray{n.holeCenter.x, n.holeCenter.y};
            break;
        case FeatureKind::Shell:
            f[QStringLiteral("kind")] = QStringLiteral("shell");
            f[QStringLiteral("thickness")] = n.thickness;
            break;
        case FeatureKind::Sketch:
        case FeatureKind::BaseShape:
            continue; // no scalar params (featureparams parity)
        }
        out.append(f);
    }
    return out;
}

} // namespace

QJsonObject describeJson(const Document& doc)
{
    QJsonObject out;
    out[QStringLiteral("units")] =
        doc.displayUnits() == DisplayUnits::Inches ? QStringLiteral("in")
                                                   : QStringLiteral("mm");
    out[QStringLiteral("entityCount")] = qint64(doc.entityCount());
    out[QStringLiteral("layerCount")] = qint64(doc.layers().size());

    QJsonArray solids;
    for (const EntityId id : doc.drawOrder()) {
        const auto* s = dynamic_cast<const SolidEntity*>(doc.entity(id));
        if (!s)
            continue;
        QJsonObject o{{QStringLiteral("id"), qint64(id)},
                      {QStringLiteral("component"), s->component}};
        // Shared solid-metrics helper — the same numbers LIST prints.
        const solidops::SolidMetrics m = solidops::solidMetrics(s->shape());
        o[QStringLiteral("volume")] = m.volume; // mm3
        o[QStringLiteral("area")] = m.area;     // mm2
        o[QStringLiteral("bbox")] = QJsonObject{
            {QStringLiteral("min"), xyz(m.bboxMin)},
            {QStringLiteral("max"), xyz(m.bboxMax)}};
        o[QStringLiteral("centroid")] = xyz(m.centroid);
        o[QStringLiteral("features")] =
            s->features ? featuresJson(*s->features) : QJsonArray{};
        solids.append(o);
    }
    out[QStringLiteral("solids")] = solids;

    QJsonArray sketches;
    for (const SketchInfo& sk : doc.sketches())
        sketches.append(QJsonObject{
            {QStringLiteral("id"), qint64(sk.id)},
            {QStringLiteral("name"), sk.name},
            {QStringLiteral("origin"), xyz(sk.plane.origin)},
            {QStringLiteral("normal"), xyz(sk.plane.normal)},
            {QStringLiteral("entityCount"),
             qint64(doc.sketchEntities(sk.id).size())}});
    out[QStringLiteral("sketches")] = sketches;

    QJsonArray layers;
    for (const Layer& l : doc.layers()) {
        // Per-type counts of the 2D entities on this layer (solids live in
        // the solids[] section; counting them here twice would only confuse).
        std::map<QString, int> counts; // sorted -> deterministic output
        qint64 total = 0;
        for (const EntityId id : doc.drawOrder()) {
            const Entity* e = doc.entity(id);
            if (e->layerId() != l.id || dynamic_cast<const SolidEntity*>(e))
                continue;
            ++counts[QLatin1String(e->typeName())];
            ++total;
        }
        QJsonObject byType;
        for (const auto& [type, n] : counts)
            byType[type] = n;
        layers.append(QJsonObject{{QStringLiteral("name"), l.name},
                                  {QStringLiteral("count"), total},
                                  {QStringLiteral("counts"), byType}});
    }
    out[QStringLiteral("layers")] = layers;

    // Import provenance: `unknownObjects` is the list the DWG work exists to
    // publish — every object the reader met and did not place, with its
    // population — and `import` carries the rest of the report (container,
    // object map size, per-type placement). Both are absent on a document that
    // did not come from an importer, so nothing changes for a native drawing.
    if (doc.hasImportReport()) {
        const QJsonObject report = doc.importReport();
        out[QStringLiteral("unknownObjects")] =
            report.value(QStringLiteral("unknownObjects")).toArray();
        out[QStringLiteral("import")] = report;
    }
    return out;
}

// The document's identity (see QueryJson.h): draw order + typeName + full JSON of
// every entity, hashed. Nothing volatile goes in — no file path, no ids of the
// journal — so the same document always hashes the same.
QString documentDigest(const Document& doc)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        hash.addData(QByteArray::number(qlonglong(id)));
        hash.addData(":");
        hash.addData(e->typeName());
        hash.addData(":");
        hash.addData(QJsonDocument(e->toJson()).toJson(QJsonDocument::Compact));
        hash.addData("\n");
    }
    return QString::fromLatin1(hash.result().toHex());
}

QString contentDigest(const Document& doc)
{
    QStringList parts;
    parts.reserve(int(doc.drawOrder().size()));
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        QJsonObject obj = e->toJson();
        // The LAYER travels as its NAME, not as the document's internal id: two
        // documents read from the same board must compare equal even if their
        // layer tables were built in another order. An id no layer answers for
        // stays the raw number (and then differs, which is the honest answer).
        const QJsonValue lid = obj.value(QStringLiteral("layer"));
        if (const Layer* l = doc.layer(LayerId(lid.toInteger())))
            obj[QStringLiteral("layer")] = l->name;
        parts.append(QString::fromLatin1(e->typeName()) + QLatin1Char(':')
                     + QString::fromLatin1(
                         QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    }
    // Sorted, so the order the objects were created in does not enter the hash —
    // and so two documents that were built from the same records in another
    // stream position still compare equal. Duplicates stay: the count matters.
    parts.sort();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    for (const QString& p : parts) {
        hash.addData(p.toUtf8());
        hash.addData("\n");
    }
    return QString::fromLatin1(hash.result().toHex());
}

} // namespace queryjson
} // namespace viki
