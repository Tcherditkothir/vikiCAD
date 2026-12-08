#include "DxfImporter.h"

#include <algorithm>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <drw_interface.h>
#include <libdwgr.h>
#include <libdxfrw.h>

#include <QJsonDocument>

#include "DwgNativeReader.h"
#include "DwgRoute.h"
#include "doc/Annotations.h"
#include "doc/Block.h"
#include "doc/StickyNote.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "geom/GeomUtil.h"

namespace viki {

QString decodeTextSymbols(const QString& raw)
{
    QString out;
    out.reserve(raw.size());
    const int n = raw.size();
    for (int i = 0; i < n; ++i) {
        if (raw.at(i) == QLatin1Char('%') && i + 2 < n &&
            raw.at(i + 1) == QLatin1Char('%')) {
            const QChar code = raw.at(i + 2).toLower();
            i += 2;
            if (code == QLatin1Char('d'))
                out += QChar(0x00B0); // degree
            else if (code == QLatin1Char('c'))
                out += QChar(0x00D8); // diameter
            else if (code == QLatin1Char('p'))
                out += QChar(0x00B1); // plus/minus
            else if (code == QLatin1Char('u') || code == QLatin1Char('o'))
                ; // underline/overline toggles: no plain-text equivalent
            else if (code == QLatin1Char('%'))
                out += QLatin1Char('%');
            else {
                out += QLatin1String("%%");
                out += raw.at(i);
            }
        } else {
            out += raw.at(i);
        }
    }
    return out;
}

QString decodeMtextContent(const QString& raw)
{
    QString out;
    out.reserve(raw.size());
    const int n = raw.size();
    for (int i = 0; i < n; ++i) {
        const QChar c = raw.at(i);
        if (c == QLatin1Char('{') || c == QLatin1Char('}'))
            continue; // formatting group braces
        if (c != QLatin1Char('\\')) {
            out += c;
            continue;
        }
        if (i + 1 >= n)
            break;
        const QChar k = raw.at(++i);
        switch (k.unicode()) {
        case '\\': case '{': case '}':
            out += k; // escaped literal
            break;
        case 'P': case 'N': case 'X':
            out += QLatin1Char('\n'); // paragraph / column / dim split
            break;
        case '~':
            out += QLatin1Char(' '); // non-breaking space
            break;
        case 'L': case 'l': case 'O': case 'o': case 'K': case 'k':
            break; // underline/overline/strike toggles
        case 'S': { // stacked fraction \S upper ^|/|# lower ;
            QString frac;
            while (i + 1 < n && raw.at(i + 1) != QLatin1Char(';'))
                frac += raw.at(++i);
            if (i + 1 < n)
                ++i; // consume ';'
            frac.replace(QLatin1Char('^'), QLatin1Char('/'));
            frac.replace(QLatin1Char('#'), QLatin1Char('/'));
            out += frac.trimmed();
            break;
        }
        case 'U': { // \U+XXXX
            if (i + 5 < n && raw.at(i + 1) == QLatin1Char('+')) {
                bool ok = false;
                const int cp = raw.mid(i + 2, 4).toInt(&ok, 16);
                if (ok) {
                    out += QChar(cp);
                    i += 5;
                    break;
                }
            }
            out += k;
            break;
        }
        // Property runs consumed up to the terminating ';':
        case 'A': case 'C': case 'c': case 'F': case 'f': case 'H':
        case 'W': case 'T': case 'Q': case 'p':
            while (i < n && raw.at(i) != QLatin1Char(';'))
                ++i;
            break;
        default:
            out += k; // unknown code: keep the character
            break;
        }
    }
    return decodeTextSymbols(out);
}

namespace {

// ACI (AutoCAD Color Index) -> RGB using libdxfrw's own table.
uint32_t aciToRgb(int aci)
{
    if (aci < 0 || aci > 255)
        return 0xFFFFFF;
    if (aci == 7)
        return 0xFFFFFF; // "white/black" — white on our dark canvas
    const unsigned char* c = DRW::dxfColors[aci];
    return uint32_t(c[0]) << 16 | uint32_t(c[1]) << 8 | uint32_t(c[2]);
}

class Builder : public DRW_Interface {
public:
    Builder()
        : doc(std::make_unique<Document>())
    {
    }

    std::unique_ptr<Document> doc;
    int imported = 0;
    int skipped = 0;
    QStringList skippedTypes;
    bool inBlock = false;
    BlockDef* currentBlock = nullptr;

    // ---- helpers ------------------------------------------------------------

    void skip(const char* type)
    {
        ++skipped;
        const QString t = QLatin1String(type);
        if (!skippedTypes.contains(t))
            skippedTypes.append(t);
    }

    void place(std::unique_ptr<Entity> e, const DRW_Entity& src)
    {
        // Layer/color resolution applies to block content too — otherwise
        // everything inside a block lands on layer 0 in white.
        const LayerId layer =
            doc->ensureLayer(QString::fromStdString(src.layer), 0xFFFFFF);
        e->setLayerId(layer);
        ColorSpec color; // default bylayer
        if (src.color24 >= 0) {
            color.byLayer = false;
            color.rgb = uint32_t(src.color24);
        } else if (src.color != 256 && src.color != 0) { // 256=bylayer, 0=byblock
            color.byLayer = false;
            color.rgb = aciToRgb(src.color);
        }
        e->setColor(color);
        if (inBlock) {
            if (currentBlock)
                currentBlock->entities.push_back(std::move(e));
            return;
        }
        doc->restoreEntity(std::move(e), doc->nextId());
        doc->setNextId(doc->nextId() + 1);
        ++imported;
    }

    // ---- tables -------------------------------------------------------------

    void addLayer(const DRW_Layer& data) override
    {
        const bool frozen = data.flags & 1;
        const bool locked = data.flags & 4;
        // Negative color = layer off in DXF convention.
        const bool off = data.color < 0;
        const int aci = std::abs(data.color);
        doc->ensureLayer(QString::fromStdString(data.name), aciToRgb(aci),
                         !(frozen || off), locked);
    }

    // ---- entities -----------------------------------------------------------

    void addPoint(const DRW_Point& data) override
    {
        // A point carrying VIKI_STICKYNOTE XDATA is one of our notes.
        bool isNote = false;
        QStringList strings;
        for (const auto& v : data.extData) {
            if (v->code() == 1001 && v->type() == DRW_Variant::STRING)
                isNote = isNote ||
                         *v->content.s == std::string("VIKI_STICKYNOTE");
            else if (v->code() == 1000 && v->type() == DRW_Variant::STRING)
                strings.append(QString::fromStdString(*v->content.s));
        }
        if (isNote && !strings.isEmpty()) {
            auto note = std::make_unique<StickyNoteEntity>();
            const QJsonObject header =
                QJsonDocument::fromJson(strings.first().toUtf8()).object();
            note->author = header[QStringLiteral("author")].toString();
            note->created = header[QStringLiteral("created")].toString();
            note->modified = header[QStringLiteral("modified")].toString();
            QString text;
            for (int i = 1; i < strings.size(); ++i)
                text += strings[i];
            note->text = text;
            note->anchor = {data.basePoint.x, data.basePoint.y};
            place(std::move(note), data);
            return;
        }
        place(std::make_unique<PointEntity>(Vec2d{data.basePoint.x, data.basePoint.y}), data);
    }

    void addLine(const DRW_Line& data) override
    {
        static int dbgCount = 0;
        if (qEnvironmentVariableIsSet("VIKI_IMPORT_DEBUG") && dbgCount++ < 4)
            fprintf(stderr, "[addLine] inBlock=%d\n", int(inBlock));
        place(std::make_unique<LineEntity>(Vec2d{data.basePoint.x, data.basePoint.y},
                                           Vec2d{data.secPoint.x, data.secPoint.y}),
              data);
    }

    void addXline(const DRW_Xline& data) override
    {
        place(std::make_unique<XLineEntity>(Vec2d{data.basePoint.x, data.basePoint.y},
                                            Vec2d{data.secPoint.x, data.secPoint.y}),
              data);
    }

    void addRay(const DRW_Ray& data) override
    {
        // Rendered as an xline for now (honest approximation, counted).
        place(std::make_unique<XLineEntity>(Vec2d{data.basePoint.x, data.basePoint.y},
                                            Vec2d{data.secPoint.x, data.secPoint.y}),
              data);
    }

    void addCircle(const DRW_Circle& data) override
    {
        place(std::make_unique<CircleEntity>(Vec2d{data.basePoint.x, data.basePoint.y},
                                             data.radious),
              data);
    }

    void addArc(const DRW_Arc& data) override
    {
        // DXF arcs: CCW from staangle to endangle (already radians here).
        const double sweep = ccwSweep(data.staangle, data.endangle);
        place(std::make_unique<ArcEntity>(Vec2d{data.basePoint.x, data.basePoint.y},
                                          data.radious, normalizeAngle(data.staangle), sweep),
              data);
    }

    void addEllipse(const DRW_Ellipse& data) override
    {
        double sta = data.staparam;
        double end = data.endparam;
        // Extrusion (0,0,-1): the ellipse plane normal points into the screen,
        // so its CCW parametric sweep runs backwards in our WCS +Z convention.
        // Center and major axis are WCS for ELLIPSE, so only the sweep flips —
        // reflect the params about 0. Without this the wrong half of a partial
        // ellipse is drawn (the "objets mal orientés" from DWG imports).
        if (data.extPoint.z < 0.0) {
            const double s = -end;
            const double e = -sta;
            sta = s;
            end = e;
        }
        if (nearEqual(sta, end) || (nearZero(sta) && nearEqual(end, 2.0 * M_PI)))
            sta = 0, end = 2.0 * M_PI;
        else if (end < sta)
            end += 2.0 * M_PI;
        place(std::make_unique<EllipseEntity>(
                  Vec2d{data.basePoint.x, data.basePoint.y},
                  Vec2d{data.secPoint.x, data.secPoint.y}, data.ratio, sta, end),
              data);
    }

    void addLWPolyline(const DRW_LWPolyline& data) override
    {
        std::vector<PolyVertex> verts;
        verts.reserve(data.vertlist.size());
        for (const auto& v : data.vertlist)
            verts.push_back({{v->x, v->y}, v->bulge});
        if (verts.size() < 2) {
            skip("degenerate-lwpolyline");
            return;
        }
        auto pl = std::make_unique<PolylineEntity>(std::move(verts),
                                                   (data.flags & 1) != 0);
        // Constant width (code 43): a wide stroke — the Gerber-trace bridge.
        // Per-vertex start/end widths (tapers) are beyond PolylineEntity.
        if (data.width > 0.0)
            pl->setWidth(data.width);
        place(std::move(pl), data);
    }

    void addPolyline(const DRW_Polyline& data) override
    {
        // Legacy 2D POLYLINE; 3D meshes are skipped.
        if (data.flags & (8 | 16 | 64)) {
            skip("3d-polyline/mesh");
            return;
        }
        std::vector<PolyVertex> verts;
        verts.reserve(data.vertlist.size());
        for (const auto& v : data.vertlist)
            verts.push_back({{v->basePoint.x, v->basePoint.y}, v->bulge});
        if (verts.size() < 2) {
            skip("degenerate-polyline");
            return;
        }
        auto pl = std::make_unique<PolylineEntity>(std::move(verts),
                                                   (data.flags & 1) != 0);
        // Legacy default widths (codes 40/41): honor a CONSTANT width only.
        if (data.defstawidth > 0.0 && data.defstawidth == data.defendwidth)
            pl->setWidth(data.defstawidth);
        place(std::move(pl), data);
    }

    void addSpline(const DRW_Spline* data) override
    {
        auto s = std::make_unique<SplineEntity>();
        s->degree = data->degree;
        s->closed = (data->flags & 1) != 0;
        for (const auto& c : data->controllist)
            s->controlPoints.push_back({c->x, c->y});
        for (const double k : data->knotslist)
            s->knots.push_back(k);
        // Weights only if meaningful (all-1 lists are common noise).
        bool nontrivial = false;
        for (const double w : data->weightlist)
            nontrivial = nontrivial || !nearEqual(w, 1.0);
        if (nontrivial && data->weightlist.size() == data->controllist.size())
            for (const double w : data->weightlist)
                s->weights.push_back(w);
        for (const auto& f : data->fitlist)
            s->fitPoints.push_back({f->x, f->y});
        if (s->controlPoints.empty() && s->fitPoints.empty()) {
            skip("empty-spline");
            return;
        }
        place(std::move(s), *data);
    }

    // ---- annotations ---------------------------------------------------------

    void addText(const DRW_Text& data) override
    {
        Vec2d pos{data.basePoint.x, data.basePoint.y};
        TextHAlign h = TextHAlign::Left;
        TextVAlign v = TextVAlign::Baseline;
        const Vec2d align{data.secPoint.x, data.secPoint.y};
        if (data.alignH == DRW_Text::HAligned || data.alignH == DRW_Text::HFit) {
            // Stretched between the two points; approximate: centered between.
            pos = (pos + align) * 0.5;
            h = TextHAlign::Center;
        } else if (data.alignH != DRW_Text::HLeft ||
                   data.alignV != DRW_Text::VBaseLine) {
            // Justified TEXT anchors at the alignment point (code 11), not
            // at the insertion point (code 10).
            pos = align;
            switch (data.alignH) {
            case DRW_Text::HCenter: h = TextHAlign::Center; break;
            case DRW_Text::HRight: h = TextHAlign::Right; break;
            case DRW_Text::HMiddle:
                h = TextHAlign::Center;
                v = TextVAlign::Middle;
                break;
            default: break;
            }
            switch (data.alignV) {
            case DRW_Text::VBottom: v = TextVAlign::Bottom; break;
            case DRW_Text::VMiddle: v = TextVAlign::Middle; break;
            case DRW_Text::VTop: v = TextVAlign::Top; break;
            default: break;
            }
        }
        auto t = std::make_unique<TextEntity>(
            pos, data.height, data.angle * M_PI / 180.0,
            decodeTextSymbols(QString::fromStdString(data.text)));
        t->hAlign = h;
        t->vAlign = v;
        place(std::move(t), data);
    }

    void addMText(const DRW_MText& data) override
    {
        double rotation = 0.0;
        const Vec2d dirVec{data.secPoint.x, data.secPoint.y};
        if (dirVec.lengthSq() > 1e-12) {
            // Code 11: X-axis direction vector — the reliable source.
            rotation = dirVec.angle();
        } else {
            // Code 50: the spec says radians but plenty of producers write
            // degrees. |v| > 2*pi cannot be a sane radian rotation.
            rotation = std::fabs(data.angle) > 2.0 * M_PI + 0.01
                           ? data.angle * M_PI / 180.0
                           : data.angle;
        }
        auto t = std::make_unique<TextEntity>(
            Vec2d{data.basePoint.x, data.basePoint.y}, data.height, rotation,
            decodeMtextContent(QString::fromStdString(data.text)));
        // Attachment point (code 71): 1..9 = (Top|Middle|Bottom)x(L|C|R).
        const int attach = std::clamp(data.textgen, 1, 9);
        switch ((attach - 1) % 3) {
        case 0: t->hAlign = TextHAlign::Left; break;
        case 1: t->hAlign = TextHAlign::Center; break;
        case 2: t->hAlign = TextHAlign::Right; break;
        }
        switch ((attach - 1) / 3) {
        case 0: t->vAlign = TextVAlign::Top; break;
        case 1: t->vAlign = TextVAlign::Middle; break;
        case 2: t->vAlign = TextVAlign::Bottom; break;
        }
        // Line spacing factor (code 44): AutoCAD "single" = 5/3 of height.
        t->lineSpacing = (data.interlin > 0 ? data.interlin : 1.0) * (5.0 / 3.0);
        // MTEXT reference rectangle width (code 41): drives word wrap. The
        // DRW default of 1.0 is the TEXT width-factor and must not be mistaken
        // for a 1mm column, so only accept a width wider than one glyph.
        if (data.widthscale > data.height * TextEntity::kCharAspect)
            t->columnWidth = data.widthscale;
        place(std::move(t), data);
    }

    void addHatch(const DRW_Hatch* data) override
    {
        auto hatch = std::make_unique<HatchEntity>();
        hatch->pattern = data->solid
                             ? QStringLiteral("SOLID")
                             : QString::fromStdString(data->name).toUpper();
        hatch->scale = data->scale > 0 ? data->scale : 1.0;
        hatch->angle = data->angle * M_PI / 180.0;
        for (const auto& loop : data->looplist) {
            std::vector<Vec2d> ring;
            std::vector<std::vector<Vec2d>> edges; // unchained boundary pieces
            for (const auto& obj : loop->objlist) {
                if (const auto* pl =
                        dynamic_cast<const DRW_LWPolyline*>(obj.get())) {
                    const size_t n = pl->vertlist.size();
                    for (size_t i = 0; i < n; ++i) {
                        const auto& v = pl->vertlist[i];
                        if (!nearZero(v->bulge) && n > 1) {
                            const auto& w = pl->vertlist[(i + 1) % n];
                            std::vector<Vec2d> pts;
                            const double sweep = 4.0 * std::atan(v->bulge);
                            const Vec2d va{v->x, v->y}, vb{w->x, w->y};
                            const double chord = va.distanceTo(vb);
                            if (chord > kGeomTol) {
                                const double radius =
                                    chord / (2.0 * std::fabs(std::sin(sweep / 2.0)));
                                const Vec2d mid = (va + vb) * 0.5;
                                const double h = radius * std::cos(sweep / 2.0) *
                                                 (v->bulge > 0 ? 1.0 : -1.0);
                                const Vec2d center =
                                    mid + (vb - va).normalized().perp() * h;
                                flattenArc(center, radius, (va - center).angle(), sweep,
                                           0.05, pts);
                                pts.pop_back();
                                ring.insert(ring.end(), pts.begin(), pts.end());
                                continue;
                            }
                        }
                        ring.push_back({v->x, v->y});
                    }
                } else if (const auto* ln = dynamic_cast<const DRW_Line*>(obj.get())) {
                    edges.push_back({{ln->basePoint.x, ln->basePoint.y},
                                     {ln->secPoint.x, ln->secPoint.y}});
                } else if (const auto* arc = dynamic_cast<const DRW_Arc*>(obj.get())) {
                    std::vector<Vec2d> pts;
                    double sweep = ccwSweep(arc->staangle, arc->endangle);
                    double start = arc->staangle;
                    if (!arc->isccw) { // clockwise edge: reverse traversal
                        start = arc->endangle;
                    }
                    flattenArc({arc->basePoint.x, arc->basePoint.y}, arc->radious,
                               start, sweep, 0.05, pts);
                    if (!arc->isccw)
                        std::reverse(pts.begin(), pts.end());
                    if (pts.size() >= 2)
                        edges.push_back(std::move(pts));
                }
            }
            // Edge loops arrive unordered/reversed in the wild: chain them
            // by endpoint proximity instead of trusting file order.
            if (!edges.empty()) {
                std::vector<Vec2d> chained;
                std::vector<bool> used(edges.size(), false);
                chained.insert(chained.end(), edges[0].begin(), edges[0].end());
                used[0] = true;
                bool grew = true;
                const double tol = 1e-6;
                while (grew) {
                    grew = false;
                    for (size_t ei = 0; ei < edges.size(); ++ei) {
                        if (used[ei])
                            continue;
                        auto piece = edges[ei];
                        if (nearEqual(chained.back(), piece.front(), tol)) {
                            chained.insert(chained.end(), piece.begin() + 1, piece.end());
                        } else if (nearEqual(chained.back(), piece.back(), tol)) {
                            std::reverse(piece.begin(), piece.end());
                            chained.insert(chained.end(), piece.begin() + 1, piece.end());
                        } else {
                            continue;
                        }
                        used[ei] = true;
                        grew = true;
                    }
                }
                if (chained.size() >= 2 && nearEqual(chained.front(), chained.back(), tol))
                    chained.pop_back();
                ring = std::move(chained);
            }
            if (ring.size() >= 3)
                hatch->rings.push_back(std::move(ring));
        }
        if (hatch->rings.empty()) {
            skip("empty-hatch");
            return;
        }
        place(std::move(hatch), *data);
    }

    // Style reference + explicit dimension text (code 1). Empty or "<>" =
    // regenerate from the measurement; anything else is a user override
    // (may carry MTEXT codes; "<>" inside is substituted at render time).
    static void applyDimText(DimensionEntity& dim, const DRW_Dimension& d)
    {
        const QString styleName = QString::fromStdString(d.getStyle());
        if (!styleName.isEmpty())
            dim.style = styleName;
        const QString t = QString::fromStdString(d.getText());
        if (!t.isEmpty() && t != QLatin1String("<>"))
            dim.textOverride = decodeMtextContent(t);
    }

    void addDimLinear(const DRW_DimLinear* data) override
    {
        auto dim = std::make_unique<DimensionEntity>();
        dim->kind = DimensionEntity::Kind::Linear;
        applyDimText(*dim, *data);
        dim->a = {data->getDef1Point().x, data->getDef1Point().y};
        dim->b = {data->getDef2Point().x, data->getDef2Point().y};
        dim->pos = {data->getDimPoint().x, data->getDimPoint().y};
        const double ang = data->getAngle() * M_PI / 180.0;
        dim->axis = Vec2d::polar(1.0, ang);
        place(std::move(dim), *data);
    }

    void addDimAlign(const DRW_DimAligned* data) override
    {
        auto dim = std::make_unique<DimensionEntity>();
        dim->kind = DimensionEntity::Kind::Aligned;
        applyDimText(*dim, *data);
        dim->a = {data->getDef1Point().x, data->getDef1Point().y};
        dim->b = {data->getDef2Point().x, data->getDef2Point().y};
        dim->pos = {data->getDimPoint().x, data->getDimPoint().y};
        place(std::move(dim), *data);
    }

    void addDimRadial(const DRW_DimRadial* data) override
    {
        auto dim = std::make_unique<DimensionEntity>();
        dim->kind = DimensionEntity::Kind::Radius;
        applyDimText(*dim, *data);
        dim->a = {data->getCenterPoint().x, data->getCenterPoint().y};
        dim->b = {data->getDiameterPoint().x, data->getDiameterPoint().y};
        dim->pos = {data->getTextPoint().x, data->getTextPoint().y};
        place(std::move(dim), *data);
    }

    void addDimDiametric(const DRW_DimDiametric* data) override
    {
        auto dim = std::make_unique<DimensionEntity>();
        dim->kind = DimensionEntity::Kind::Diameter;
        applyDimText(*dim, *data);
        const Vec2d p1{data->getDiameter1Point().x, data->getDiameter1Point().y};
        const Vec2d p2{data->getDiameter2Point().x, data->getDiameter2Point().y};
        dim->a = (p1 + p2) * 0.5;
        dim->b = p1;
        dim->pos = {data->getTextPoint().x, data->getTextPoint().y};
        place(std::move(dim), *data);
    }

    void addDimAngular3P(const DRW_DimAngular3p* data) override
    {
        auto dim = std::make_unique<DimensionEntity>();
        dim->kind = DimensionEntity::Kind::Angular;
        applyDimText(*dim, *data);
        dim->a = {data->getVertexPoint().x, data->getVertexPoint().y};
        dim->b = {data->getFirstLine().x, data->getFirstLine().y};
        dim->c = {data->getSecondLine().x, data->getSecondLine().y};
        dim->pos = {data->getDimPoint().x, data->getDimPoint().y};
        place(std::move(dim), *data);
    }

    void addLeader(const DRW_Leader* data) override
    {
        auto leader = std::make_unique<LeaderEntity>();
        for (const auto& v : data->vertexlist)
            leader->points.push_back({v->x, v->y});
        if (leader->points.size() < 2) {
            skip("degenerate-leader");
            return;
        }
        place(std::move(leader), *data);
    }

    // ---- unsupported (counted, will land in later milestones) ---------------

    void addInsert(const DRW_Insert& data) override
    {
        static int dbgCount = 0;
        if (qEnvironmentVariableIsSet("VIKI_IMPORT_DEBUG") && dbgCount++ < 8)
            fprintf(stderr, "[addInsert] block=%s inBlock=%d\n", data.name.c_str(),
                    int(inBlock));
        auto ins = std::make_unique<InsertEntity>();
        ins->blockName = QString::fromStdString(data.name);
        ins->position = {data.basePoint.x, data.basePoint.y};
        // libdxfrw normalizes INSERT rotation to radians at parse time.
        ins->rotation = data.angle;
        ins->scale = data.xscale;
        if (!nearEqual(data.yscale, data.xscale))
            ins->scaleY = data.yscale;
        place(std::move(ins), data);
    }
    void addDimAngular(const DRW_DimAngular*) override { skip("dimension-2line"); }
    void addDimOrdinate(const DRW_DimOrdinate*) override { skip("dimension-ordinate"); }
    void addTrace(const DRW_Trace&) override { skip("trace"); }
    void add3dFace(const DRW_3Dface&) override { skip("3dface"); }
    void addSolid(const DRW_Solid&) override { skip("solid-fill"); }
    void addViewport(const DRW_Viewport&) override { skip("viewport"); }
    void addImage(const DRW_Image*) override { skip("image"); }

    // ---- blocks: definitions dropped for now ---------------------------------

    void addBlock(const DRW_Block& data) override
    {
        if (qEnvironmentVariableIsSet("VIKI_IMPORT_DEBUG"))
            fprintf(stderr, "[addBlock] %s (inBlock was %d)\n", data.name.c_str(),
                    int(inBlock));
        inBlock = true;
        const QString name = QString::fromStdString(data.name);
        // Skip anonymous/system blocks (*Model_Space, *Paper_Space, *D...).
        if (name.startsWith(QLatin1Char('*'))) {
            currentBlock = nullptr;
            return;
        }
        currentBlock =
            doc->createBlock(name, {data.basePoint.x, data.basePoint.y});
    }
    void setBlock(const int) override {}
    void endBlock() override
    {
        if (qEnvironmentVariableIsSet("VIKI_IMPORT_DEBUG"))
            fprintf(stderr, "[endBlock]\n");
        inBlock = false;
        currentBlock = nullptr;
    }

    // ---- uninteresting callbacks ---------------------------------------------

    void addHeader(const DRW_Header* data) override
    {
        // $INSUNITS: 1 = inches, 4 = mm (default mm).
        auto it = data->vars.find("$INSUNITS");
        if (it != data->vars.end() && it->second->type() == DRW_Variant::INTEGER) {
            const int units = it->second->content.i;
            doc->setDisplayUnits(units == 1 ? DisplayUnits::Inches
                                            : DisplayUnits::Millimeters);
        }
    }
    void addLType(const DRW_LType&) override {}
    void addDimStyle(const DRW_Dimstyle& data) override
    {
        // Bring over the sizes that drive regeneration; DIMSCALE is baked in
        // (we render absolute sizes, not a global scale variable).
        DimStyle s;
        s.name = QString::fromStdString(data.name);
        if (s.name.isEmpty())
            return;
        const double k = data.dimscale > 0 ? data.dimscale : 1.0;
        if (data.dimtxt > 0)
            s.textHeight = data.dimtxt * k;
        if (data.dimasz > 0)
            s.arrowSize = data.dimasz * k;
        s.extOffset = data.dimexo * k;
        s.extBeyond = data.dimexe * k;
        s.textGap = std::fabs(data.dimgap) * k;
        s.decimals = std::clamp(data.dimdec, 0, 8);
        // DIMPOST (code 3): prefix/suffix template applied to the value.
        s.dimpost = QString::fromStdString(data.dimpost);
        doc->upsertDimStyle(s);
    }
    void addVport(const DRW_Vport&) override {}
    void addTextStyle(const DRW_Textstyle&) override {}
    void addAppId(const DRW_AppId&) override {}
    void addKnot(const DRW_Entity&) override {}
    void linkImage(const DRW_ImageDef*) override {}
    void addComment(const char*) override {}
    void addPlotSettings(const DRW_PlotSettings*) override {}

    // Writer side — never called on import.
    void writeHeader(DRW_Header&) override {}
    void writeBlocks() override {}
    void writeBlockRecords() override {}
    void writeEntities() override {}
    void writeLTypes() override {}
    void writeLayers() override {}
    void writeTextstyles() override {}
    void writeVports() override {}
    void writeDimstyles() override {}
    void writeObjects() override {}
    void writeAppId() override {}
};

} // namespace

namespace {

DxfImportResult finish(Builder& builder)
{
    DxfImportResult result;
    result.ok = true;
    result.imported = builder.imported;
    result.skipped = builder.skipped;
    result.skippedTypes = builder.skippedTypes;
    result.document = std::move(builder.doc);
    return result;
}

} // namespace

DxfImportResult importDxf(const QString& path)
{
    Builder builder;
    dxfRW reader(path.toUtf8().constData());
    if (!reader.read(&builder, /*ext=*/true)) {
        DxfImportResult result;
        result.error = QStringLiteral("failed to parse DXF: %1").arg(path);
        return result;
    }
    return finish(builder);
}

namespace {

// AC1032 (2018+) DWGs are beyond libdxfrw's reader. Fall back to GNU
// LibreDWG's dwg2dxf converter when it is installed (PATH or ~/.local/bin).
QString findDwg2dxfTool()
{
    QString tool = QStandardPaths::findExecutable(QStringLiteral("dwg2dxf"));
    if (tool.isEmpty())
        tool = QStandardPaths::findExecutable(
            QStringLiteral("dwg2dxf"),
            {QDir::homePath() + QStringLiteral("/.local/bin")});
    return tool;
}

// "LibreDWG 0.13.3" — the refuser is named with its version so a refusal can be
// re-judged after an upgrade. Falls back to the bare product name.
QString dwgConverterProduct()
{
    static const QString product = [] {
        const QString tool = findDwg2dxfTool();
        if (tool.isEmpty())
            return QStringLiteral("LibreDWG");
        QProcess proc;
        proc.start(tool, {QStringLiteral("--version")});
        if (!proc.waitForFinished(5000))
            return QStringLiteral("LibreDWG");
        const QString out =
            QString::fromLocal8Bit(proc.readAllStandardOutput()).trimmed();
        // dwg2dxf prints "dwg2dxf 0.13.3" (GNU LibreDWG).
        const QStringList parts = out.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (parts.size() >= 2 && parts.first().startsWith(QLatin1String("dwg2dxf")))
            return QStringLiteral("LibreDWG %1").arg(parts.at(1));
        return QStringLiteral("LibreDWG");
    }();
    return product;
}

// A converter dump is mostly repeated warnings (measured 2026-12-07: 48 869 o
// for one 10 Mo DWG, 344 ERROR lines buried after 197 warnings). Keeping the
// first 4 000 bytes kept only "Unknown flag" noise and lost the diagnosis, so a
// long dump keeps its ERROR lines — the diagnosis — and its end, where an
// interrupted read shows up.
QString cappedDetail(const QString& text, int cap = 4000)
{
    const QString dump = text.trimmed();
    if (dump.size() <= cap)
        return dump;

    QStringList errors;
    const QStringList lines = dump.split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.startsWith(QStringLiteral("ERROR"), Qt::CaseInsensitive))
            continue;
        errors.append(trimmed);
        if (errors.size() == 12)
            break;
    }

    const QString tail = dump.right(qMin(1200, dump.size()));
    return errors.join(QLatin1Char('\n')) + QStringLiteral("\n… (journal complet : ") +
           QString::number(dump.size()) + QStringLiteral(" octets ; fin du journal) …\n") +
           tail;
}

} // namespace

QString dwgFormatLabel(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray head = f.read(6);
    if (head.size() != 6 || !head.startsWith("AC"))
        return QString();
    const QString code = QString::fromLatin1(head);
    // The generation table lives in DwgRoute.cpp, with the routing decision
    // that reads it. A second copy here is how "AC1027 (2013)" in a refusal
    // and "AC1027" in a route drift apart.
    const QString generation = dwgGenerationLabel(code);
    if (generation.isEmpty())
        return code;
    return QStringLiteral("%1 (%2)").arg(code, generation);
}

QString dwgCauseLine(const QString& rawLog)
{
    const QStringList lines = rawLog.split(QLatin1Char('\n'));
    auto firstWith = [&lines](const QString& prefix) -> QString {
        for (const QString& line : lines) {
            const QString t = line.trimmed();
            if (t.startsWith(prefix, Qt::CaseInsensitive))
                return t.mid(prefix.size()).trimmed();
        }
        return QString();
    };
    QString cause = firstWith(QStringLiteral("ERROR:"));
    if (cause.isEmpty())
        cause = firstWith(QStringLiteral("Warning:"));
    if (cause.isEmpty()) {
        for (const QString& line : lines) {
            if (!line.trimmed().isEmpty()) {
                cause = line.trimmed();
                break;
            }
        }
    }
    if (cause.endsWith(QLatin1Char('.')))
        cause.chop(1);
    // One line: a converter can wrap its own log lines.
    cause.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (cause.size() > 160)
        cause = cause.left(157) + QStringLiteral("...");
    return cause;
}

QString dwgUnreadableMessage(const QString& formatLabel, const QString& cause,
                             const QString& sourcePath)
{
    const QString format =
        formatLabel.isEmpty() ? QStringLiteral("This DWG")
                              : QStringLiteral("This %1 DWG").arg(formatLabel);
    const QString why =
        cause.isEmpty() ? QStringLiteral("no cause was reported by the reader")
                        : cause;
    // A DXF re-export is the remedy that always works (vikiCAD reads DXF
    // natively); a newer LibreDWG is the second one, because it is what makes
    // the converter chain read more 2004+ drawings. When a DXF of the same
    // drawing already sits next to the DWG, the first remedy is already done:
    // name it instead of describing it. (The 2026-12-07 corpus had 896 DXF and
    // none sharing a DWG's name — measured 0/896 — so this is a real find when
    // it triggers, not noise.)
    QString neighbour;
    if (!sourcePath.isEmpty()) {
        const QFileInfo info(sourcePath);
        const QString dxf =
            info.dir().filePath(info.completeBaseName() + QStringLiteral(".dxf"));
        if (QFileInfo::exists(dxf)) {
            neighbour =
                QStringLiteral(" A DXF of this drawing already exists next to "
                               "it — open that one: %1.")
                    .arg(dxf);
        }
    }
    return QStringLiteral(
               "%1 is not readable by vikiCAD: %2. "
               "Remedy, in order: (1) re-export the drawing as DXF from "
               "AutoCAD (File > Save As > DXF) and open that — vikiCAD reads "
               "DXF natively; (2) install a newer LibreDWG, whose dwg2dxf "
               "converter reads more 2004+ drawings than %3 does.%4 "
               "See docs/DWG_NATIF.md.")
        .arg(format, why, dwgConverterProduct(), neighbour);
}

namespace {

// The one DWG refusal every channel reports (CLI `import`/`open`, File > Open):
// the raw converter log never becomes the message, it becomes `detail`.
DxfImportResult dwgRefusal(const QString& formatLabel, const QString& cause,
                           const QString& detail, const QString& sourcePath)
{
    DxfImportResult result;
    result.error = dwgUnreadableMessage(formatLabel, cause, sourcePath);
    result.detail = cappedDetail(detail);
    return result;
}

// AC1032 (2018+) DWGs are beyond libdxfrw's reader. Fall back to GNU
// LibreDWG's dwg2dxf converter when it is installed (PATH or ~/.local/bin).
DxfImportResult importDwgViaLibredwg(const QString& path,
                                     const QString& formatLabel,
                                     const QString& reason)
{
    const QString tool = findDwg2dxfTool();
    if (tool.isEmpty())
        return dwgRefusal(formatLabel,
                          QStringLiteral("the dwg2dxf fallback converter "
                                         "(GNU LibreDWG) is not installed"),
                          reason, path);

    QTemporaryDir tmp;
    const QString dxfPath = tmp.filePath(QStringLiteral("converted.dxf"));
    QProcess proc;
    proc.start(tool, {QStringLiteral("-y"), QStringLiteral("-o"), dxfPath, path});
    const bool finished = proc.waitForFinished(120000);
    // Read the dump ONCE: readAllStandardError drains the pipe, so a second call
    // in a later branch would return nothing (measured: the "unparsable DXF"
    // refusal published a detail with no converter log at all).
    const QString log = QString::fromLocal8Bit(proc.readAllStandardError());
    if (!finished || proc.exitCode() != 0) {
        return dwgRefusal(formatLabel, dwgCauseLine(log),
                          log + QLatin1Char('\n') + reason, path);
    }
    if (!QFile::exists(dxfPath))
        return dwgRefusal(formatLabel,
                          QStringLiteral("dwg2dxf reported success but wrote no "
                                         "DXF"),
                          reason, path);

    // No "final EOF marker" test here, on purpose: dwg2dxf 0.13.3 does not write
    // one at all on some files. Measured 2026-12-07 on `papineau -marie-anne.dwg`
    // (healthy 8,9 Mo DWG): 1 059 978 o, sections HEADER/CLASSES/TABLES/BLOCKS,
    // ends on `0/ENDSEC`, and the very same converter writes `0/EOF` on
    // `info_index_carto_1000-1.dwg`. Requiring the marker refused a file the
    // converter had decoded, so the completeness of the DXF is judged by the
    // reader that actually has to consume it (importDxf below), not by a byte
    // pattern that LibreDWG only sometimes emits.
    DxfImportResult converted = importDxf(dxfPath);
    if (!converted.ok) {
        // Replace the temp-path parse error with the same actionable sentence,
        // and keep BOTH diagnoses in detail: the converter's own dump and the
        // reader's refusal.
        DxfImportResult result = dwgRefusal(
            formatLabel,
            QStringLiteral("the DXF LibreDWG converted from it could not be "
                           "parsed"),
            log + QLatin1Char('\n') + converted.error, path);
        return result;
    }
    converted.reader = QStringLiteral("dwg2dxf");
    converted.dwgVersion = formatLabel;
    converted.skippedTypes.append(QStringLiteral("via-dwg2dxf"));
    return converted;
}

} // namespace

DxfImportResult importDwg(const QString& path)
{
    QElapsedTimer timer;
    timer.start();
    // THE decision (core/io/DwgRoute.h), read from the six-byte signature once
    // and reused by every channel: the CLI verbs, the GUI's File > Open and —
    // through `vikicad-cli dwg-route` — the Obsidian plugin. No channel keeps
    // its own copy of the version table (docs/LESSONS.md).
    const DwgRoute route = dwgRoute(path);
    const QString formatLabel = route.label();

    if (route.reader == DwgReaderKind::Refused) {
        DxfImportResult result;
        result.error = QStringLiteral("%1 is not a drawing vikiCAD can read: "
                                      "%2. %3")
                           .arg(QFileInfo(path).fileName(), route.reason,
                                route.remedy);
        result.detail = dwgRouteLine(route);
        result.elapsedMs = timer.elapsed();
        return result;
    }

    QString nativeDiagnosis;
    if (route.isNative()) {
        DwgNativeResult native = importDwgNative(path);
        if (native.ok) {
            DxfImportResult result;
            result.ok = true;
            result.reader = QStringLiteral("native");
            result.dwgVersion = formatLabel;
            result.elapsedMs = native.elapsedMs;
            result.detail = native.detail;
            result.imported = native.imported;
            result.skipped = native.skipped;
            result.skippedTypes = native.skippedTypes;
            result.typeCounts = native.typeCounts;
            result.importReport = native.report;
            result.document = std::move(native.document);
            // The provenance rides on the DOCUMENT, attached here where the
            // report is produced: every caller that saves the document (CLI
            // `import --save-as`, File > Open, the bench) then keeps
            // `unknownObjects` in `query --describe` without having to
            // remember a second step. Measured by the DWG-C5 bench: while this
            // lived in the callers, `vikicad-cli import` forgot it and the
            // named losses of an import vanished at the first save.
            if (!result.importReport.isEmpty())
                result.document->setImportReport(result.importReport);
            return result;
        }
        if (native.fatal) {
            // Past the reader's memory budget: the converter chain would cost
            // more, not less (10 Go measured on the two 520 Mo drawings), so
            // the refusal is final instead of being retried on another reader.
            DxfImportResult result =
                dwgRefusal(formatLabel, native.error, native.detail, path);
            result.elapsedMs = timer.elapsed();
            return result;
        }
        // Any other native failure keeps the historic chain as the safety net;
        // its diagnosis is preserved in the detail, never swallowed.
        nativeDiagnosis =
            QStringLiteral("%1: the native reader could not read it (%2)\n%3")
                .arg(dwgRouteLine(route), native.error, native.detail);
    }

    DxfImportResult result;
    Builder builder;
    dwgR reader(path.toUtf8().constData());
    if (reader.read(&builder, /*ext=*/true)) {
        result = finish(builder);
        result.reader = QStringLiteral("libdxfrw");
        result.dwgVersion = formatLabel;
    } else {
        const QString reason =
            QStringLiteral("libdxfrw cannot read this DWG (2018+ format or "
                           "damaged) [dwg error %1]")
                .arg(int(reader.getError()));
        result = importDwgViaLibredwg(path, formatLabel, reason);
    }
    if (!nativeDiagnosis.isEmpty())
        result.detail = nativeDiagnosis + result.detail;
    result.elapsedMs = timer.elapsed();

    // The silence this work exists to remove: a DWG that answers `ok` with an
    // empty document. A blank drawing is possible, but it must SAY so — and a
    // drawing whose objects were all left out is a refusal with the types
    // named, never a success with 0 entities.
    if (result.ok && result.imported == 0) {
        if (result.skipped > 0) {
            const QString types =
                result.skippedTypes.isEmpty()
                    ? QStringLiteral("unnamed types")
                    : result.skippedTypes.join(QStringLiteral(", "));
            DxfImportResult refusal = dwgRefusal(
                formatLabel,
                QStringLiteral("it decoded %1 object(s) and mapped none of "
                               "them (types: %2)")
                    .arg(result.skipped)
                    .arg(types),
                result.detail, path);
            refusal.skipped = result.skipped;
            refusal.skippedTypes = result.skippedTypes;
            refusal.reader = result.reader;
            refusal.dwgVersion = result.dwgVersion;
            refusal.elapsedMs = result.elapsedMs;
            return refusal;
        }
        result.detail = QStringLiteral("the drawing decoded to no entity at "
                                       "all: it is empty (no object carried "
                                       "geometry)\n") +
                        result.detail;
    }
    return result;
}

QString dxfImportSummary(const DxfImportResult& result, const QString& path)
{
    // One sentence, three shapes: a plain DXF, a DWG read in-tree, a DWG read
    // by the converter chain. The reader is named on every DWG success so
    // "which path produced these numbers" is never inferred from a guess.
    QString msg = QStringLiteral("Imported %1 entities from %2")
                      .arg(result.imported)
                      .arg(path);
    if (!result.dwgVersion.isEmpty()) {
        if (result.reader == QLatin1String("native")) {
            msg += QStringLiteral(" — %1 read by the native reader")
                       .arg(result.dwgVersion);
        } else if (!result.reader.isEmpty()) {
            msg += QStringLiteral(" — %1 read by the %2 chain")
                       .arg(result.dwgVersion, result.reader);
        } else {
            msg += QStringLiteral(" — %1").arg(result.dwgVersion);
        }
    }
    if (result.elapsedMs > 0)
        msg += QStringLiteral(" in %1 s").arg(result.elapsedMs / 1000.0, 0, 'f', 2);
    if (result.imported == 0 && result.skipped == 0) {
        // A legitimately empty drawing still speaks: silence here is the defect
        // the DWG work removes.
        msg += QStringLiteral(" — the drawing is empty (0 object carried "
                              "geometry)");
    } else if (result.imported == 0) {
        msg += QStringLiteral(" — ⚠ none mapped: %1 object(s) of types the "
                              "reader does not map (%2)")
                   .arg(result.skipped)
                   .arg(result.skippedTypes.join(QStringLiteral(", ")));
    } else if (result.skipped > 0) {
        msg += QStringLiteral(", %1 object(s) left out by name (%2)")
                   .arg(result.skipped)
                   .arg(result.skippedTypes.join(QStringLiteral(", ")));
    }
    if (result.skippedTypes.contains(QStringLiteral("via-dwg2dxf")))
        msg += QStringLiteral(" [converted by LibreDWG's dwg2dxf]");
    return msg;
}

} // namespace viki
