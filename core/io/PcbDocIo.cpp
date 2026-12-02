#include "PcbDocIo.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QVector>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocPadStack.h"
#include "io/altium/Board6Io.h"
#include "io/altium/Cfb.h"
#include "pcb/LayerTable.h"
#include "pcb/PadStack.h"
#include "pcb/Polygon.h"

// Format reference (read, not guessed — no code copied): KiCad 9.0's GPLv3+
// Altium importer, which is also this reader's independent judge.
//   pcbnew/pcb_io/altium/altium_parser.ksy        (Kaitai spec: pad, track,
//                                                  via, arc, fill, region)
//   pcbnew/pcb_io/altium/altium_parser_pcb.cpp    (APAD6, ATRACK6, AVIA6,
//                                                  AARC6, AREGION6 ctors)
//   pcbnew/pcb_io/altium/altium_parser_pcb.h      (ALTIUM_LAYER numbering)
// The offsets below are the ones that code reads, and every one of them was
// re-measured on the two S5M0 boards before being used here.

namespace viki {
namespace {

using altium::rd16;
using altium::rd32;

constexpr double kMilMm = 0.0254;
// Altium's PCB internal unit: 1/10 000 mil. Proven by the board extents, not
// by a comment in a header (see the .h).
constexpr double kUnitMm = kMilMm * 1e-4;
constexpr int kNoNet = 0xFFFF; // net code written for "not on a net"
constexpr int kNoIndex = 0xFFFF;
// Two points closer than this are the same point: 1 nm, the resolution
// pcb/Polygon.h quantises a zone contour on (kQuantum). It is only used to
// recognise the vertex the file repeats to CLOSE a ring.
constexpr double kSamePointMm = 1e-6;

// ------------------------------------------------------------------ layers
//
// The Altium layer table lives in pcb/LayerTable.h: the router puts a new track
// on a layer and needs the same number -> name/colour/paint-rank mapping the
// reader uses to CREATE those layers. One table, two callers.
using pcb::PcbLayerInfo;
using pcb::pcbLayerInfo;

bool isCopper(int layer) { return pcb::isCopperLayer(layer); }

// --------------------------------------------------------- ASCII property records

// Nets6 / Components6 / Polygons6: u32 length, then "|KEY=VALUE|...\0".
// Returns false when the run does not land exactly on the stream size.
bool asciiRecords(const QByteArray& data, QVector<QByteArray>& out)
{
    out.clear();
    int off = 0;
    while (off + 4 <= data.size()) {
        const int len = int(rd32(data, off));
        if (len <= 0 || len > data.size() - off - 4)
            return false;
        out.append(data.mid(off + 4, len));
        off += 4 + len;
    }
    return off == data.size();
}

QHash<QString, QString> recordProps(const QByteArray& rec)
{
    QHash<QString, QString> kv;
    const int nul = int(rec.indexOf('\0'));
    const QByteArray body = nul >= 0 ? rec.left(nul) : rec;
    for (const QByteArray& field : body.split('|')) {
        const int eq = int(field.indexOf('='));
        if (eq <= 0)
            continue;
        kv.insert(QString::fromLatin1(field.left(eq)),
                  QString::fromLatin1(field.mid(eq + 1)));
    }
    return kv;
}

// The same records, in FILE ORDER: a design rule's parameters are ordered by
// the file and that order is what a report prints (the MIDLAYER1_MINWIDTH,
// MIDLAYER2_MINWIDTH, ... table of a Width rule, for instance).
QVector<QPair<QString, QString>> orderedProps(const QByteArray& rec)
{
    QVector<QPair<QString, QString>> out;
    const int nul = int(rec.indexOf('\0'));
    const QByteArray body = nul >= 0 ? rec.left(nul) : rec;
    for (const QByteArray& field : body.split('|')) {
        const int eq = int(field.indexOf('='));
        if (eq <= 0)
            continue;
        out.append({QString::fromLatin1(field.left(eq)),
                    QString::fromLatin1(field.mid(eq + 1))});
    }
    return out;
}

// "5657.4803mil" / "0.5mm" / "1in" -> mm. Bare numbers are taken as millimetres
// (Altium always writes a suffix on geometry; a bare value is a ratio, e.g.
// ROTATION, which never goes through here).
double lengthMm(QString s)
{
    s = s.trimmed();
    double scale = 1.0;
    if (s.endsWith(QLatin1String("mil"), Qt::CaseInsensitive)) {
        scale = kMilMm;
        s.chop(3);
    } else if (s.endsWith(QLatin1String("mm"), Qt::CaseInsensitive)) {
        s.chop(2);
    } else if (s.endsWith(QLatin1String("in"), Qt::CaseInsensitive)) {
        scale = 25.4;
        s.chop(2);
    }
    bool ok = false;
    const double v = s.trimmed().toDouble(&ok);
    return ok ? v * scale : 0.0;
}

// Polygons6 stores a name as a comma-separated byte list: "71,78,68,...".
QString polygonName(const QString& raw)
{
    const QStringList parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    QByteArray bytes;
    bytes.reserve(parts.size());
    for (const QString& p : parts) {
        bool ok = false;
        const int v = p.trimmed().toInt(&ok);
        if (ok && v > 0 && v < 256)
            bytes.append(char(v));
    }
    if (bytes.isEmpty())
        return raw;
    return QString::fromLatin1(bytes);
}

// ------------------------------------------------------------- binary records

// One length-prefixed sub-record starting at `off`; advances `off` past it.
// Returns false when the length runs past the buffer.
bool takeSub(const QByteArray& data, int& off, QByteArray& out)
{
    if (off + 4 > data.size())
        return false;
    const int len = int(rd32(data, off));
    off += 4;
    if (len < 0 || len > data.size() - off)
        return false;
    out = data.mid(off, len);
    off += len;
    return true;
}

double f64(const QByteArray& d, int o)
{
    if (o < 0 || o + 8 > d.size())
        return 0.0;
    double v = 0.0;
    std::memcpy(&v, d.constData() + o, 8);
    return v;
}

qint32 s32(const QByteArray& d, int o)
{
    return qint32(rd32(d, o));
}

Vec2d pointMm(const QByteArray& d, int o)
{
    return Vec2d{s32(d, o) * kUnitMm, s32(d, o + 4) * kUnitMm};
}

// ------------------------------------------------------------------ reader

class Reader {
public:
    explicit Reader(PcbDocImportResult& res) : m_res(&res)
    {
        res.document = std::make_unique<Document>();
        m_doc = res.document.get();
    }

    bool run(const altium::Cfb& cfb);
    bool read(const QString& path);

private:
    void warn(const QString& w) { m_res->warnings.append(w); }
    LayerId layerFor(int layer);
    EntityId add(std::unique_ptr<Entity> e, int layer, const char* role, int netIndex);
    void tagNet(EntityId id, int netIndex);

    // geometry helpers
    EntityId addStroke(const std::vector<Vec2d>& pts, bool closed, double width, int layer,
                       const char* role, int netIndex);
    EntityId addPad(const Vec2d& center, const Vec2d& size, double rotationRad, int shape,
                    int layer, int netIndex, int compIndex, const QString& padName,
                    const pcb::PadStack& stack);
    // PCB-IMPORT-PASTE — the paste and solder-mask openings a pad carries. The
    // reader RESOLVES the expansion (it holds the design rules) and writes it
    // on the pad; the Gerber writer builds the opening (see the block above the
    // definition, and why the opening is a projection and not an entity).
    void attachMaskOpenings(EntityId id, const Vec2d& size, int padLayer, const QString& ref,
                            const QString& padName, const QByteArray& sub5);
    double maskRuleMm(const char* kind, const QString& component, int layerCode, bool* found) const;
    QString designatorOf(int compIndex) const;
    void addArc(const QByteArray& sub, int layer, int netIndex);

    void nets(const QByteArray& data);
    void components(const QByteArray& data);
    void texts(const QByteArray& data);
    void polygons(const QByteArray& data);
    void classes(const QByteArray& data);
    void rules(const QByteArray& data);
    void pads(const QByteArray& data);
    void tracks(const QByteArray& data);
    void arcs(const QByteArray& data);
    void vias(const QByteArray& data);
    void fills(const QByteArray& data);
    void regions(const QByteArray& data);
    // LIB-8 — `Board6`: the board's own contour and layer stack. Not a drawing
    // record: it writes NO entity, it fills the "pcb_board" design object.
    void board(const QByteArray& data);

    Document* m_doc = nullptr;
    PcbDocImportResult* m_res = nullptr;
    QHash<int, LayerId> m_layers;

    QStringList m_netNames;
    struct Comp {
        QString designator;
        QString pattern;
        Vec2d pos;
        double rotation = 0.0;
        int layer = 1;
    };
    QVector<Comp> m_comps;
    struct Polygon {
        QString name;
        int net = kNoNet;
        int layer = 1;
        // A4 — the outline the record states, as a Ring: the closing vertex the
        // file repeats is dropped (pcb/Polygon.h `Ring`), arcs are refused by
        // name rather than approximated.
        pcb::Ring contour;
        int vertices = 0;  // VXn/VYn pairs the record carries
        int arcs = 0;      // segments the record states as an arc (KINDn != 0)
        QString zone;      // "Z1": the name its Regions6 fill is filed under
        bool contourAttached = false; // the first `region` of it took the tag
    };
    QVector<Polygon> m_polygons;
    int m_zoneSeq = 0; // A4 — names imported pours Z1, Z2, … in record order
    pcb::NetClassSet m_classes;
    pcb::DesignRuleSet m_rules;

    bool m_haveBounds = false;
    void noteBounds(const Vec2d& p);
};

LayerId Reader::layerFor(int layer)
{
    const auto it = m_layers.constFind(layer);
    if (it != m_layers.constEnd())
        return *it;
    const PcbLayerInfo info = pcbLayerInfo(layer);
    const LayerId id = m_doc->ensureLayer(info.name, info.rgb);
    m_doc->setLayerRank(id, info.rank);
    m_layers.insert(layer, id);
    m_res->stats.layers.append(info.name);
    return id;
}

void Reader::noteBounds(const Vec2d& p)
{
    PcbDocStats& st = m_res->stats;
    if (!m_haveBounds) {
        st.minX = st.maxX = p.x;
        st.minY = st.maxY = p.y;
        m_haveBounds = true;
        return;
    }
    st.minX = std::min(st.minX, p.x);
    st.maxX = std::max(st.maxX, p.x);
    st.minY = std::min(st.minY, p.y);
    st.maxY = std::max(st.maxY, p.y);
}

void Reader::tagNet(EntityId id, int netIndex)
{
    Entity* e = m_doc->entity(id);
    if (!e)
        return;
    const bool onNet = netIndex >= 0 && netIndex < m_netNames.size();
    e->setExtraValue(QStringLiteral("pcb.net"), onNet ? m_netNames.at(netIndex) : QString());
}

EntityId Reader::add(std::unique_ptr<Entity> e, int layer, const char* role, int netIndex)
{
    const LayerId id = layerFor(layer);
    e->setLayerId(id);
    e->setExtraValue(QStringLiteral("pcb.role"), QString::fromLatin1(role));
    e->setExtraValue(QStringLiteral("pcb.layer"), layer);
    const EntityId eid = m_doc->addEntity(std::move(e));
    tagNet(eid, netIndex);
    m_res->stats.entities += 1;
    return eid;
}

EntityId Reader::addStroke(const std::vector<Vec2d>& pts, bool closed, double width, int layer,
                           const char* role, int netIndex)
{
    if (pts.size() < 2)
        return kInvalidEntityId;
    std::vector<PolyVertex> verts;
    verts.reserve(pts.size());
    for (const Vec2d& p : pts)
        verts.push_back(PolyVertex{p, 0.0});
    auto poly = std::make_unique<PolylineEntity>(std::move(verts), closed);
    if (width > 0.0)
        poly->setWidth(width);
    const EntityId id = add(std::move(poly), layer, role, netIndex);
    if (netIndex >= 0 && netIndex < m_netNames.size())
        for (const Vec2d& p : pts)
            noteBounds(p);
    return id;
}

// Pad shapes as Altium numbers them: 1 circle/oval, 2 rect, 3 octagon.
// An "oval" pad is shape 1 with two DIFFERENT sides: drawing it as a circle of
// radius max/2 would swell it by (max-min)/2 on the short axis — measured on
// R102.2 of S5M0PCBA1, that is 0.15 mm of phantom copper, which is more than
// the board's whole 4 mil clearance rule. So it is drawn as what it is: a
// stadium (a capsule) whose core is a segment along the long axis.
//
// THE OUTLINE ITSELF lives in pcb/PadStack.h (padGeometry) since M9: the DRC and
// the per-layer commands build a pad at another size with the SAME function, so
// "this pad on this layer" cannot mean two different outlines depending on who
// asks. What stays here is the reader's own decision about WHICH shape a code
// means, including the historic one this file has always taken: a round pad is
// drawn as a circle whatever its code says, except a rectangular one. The same
// decision builds the pad's mask apertures (t_20b36d33), so a paste opening
// cannot be a different shape from the pad it belongs to.
pcb::PadShape padShapeOf(const Vec2d& size, int shapeCode)
{
    // The rule itself lives in pcb/PadStack.h: the pad's mask apertures and the
    // .PcbLib bridge ask the same question and must get the same answer.
    return pcb::padShapeFromAltium(size, shapeCode);
}

QString Reader::designatorOf(int compIndex) const
{
    return compIndex >= 0 && compIndex < m_comps.size() ? m_comps.at(compIndex).designator
                                                        : QString();
}

EntityId Reader::addPad(const Vec2d& center, const Vec2d& size, double rotationRad, int shape,
                        int layer, int netIndex, int compIndex, const QString& padName,
                        const pcb::PadStack& stack)
{
    const QString ref = designatorOf(compIndex);
    EntityId id = kInvalidEntityId;
    const bool onNet = netIndex >= 0 && netIndex < m_netNames.size();

    const pcb::PadGeometry g =
        pcb::padGeometry(center, pcb::PadSize{size.x, size.y}, rotationRad, padShapeOf(size, shape));
    if (g.circle) {
        auto c = std::make_unique<CircleEntity>(g.centre, g.radius);
        id = add(std::move(c), layer, "pad", netIndex);
        if (onNet) {
            // A circle's ring is not walked by addStroke, so its extent has to
            // be taken here or the copper bounds would stop at the centre.
            const double r = g.radius;
            noteBounds(Vec2d{g.centre.x - r, g.centre.y - r});
            noteBounds(Vec2d{g.centre.x + r, g.centre.y + r});
        }
    } else {
        id = addStroke(g.outline, true, 0.0, layer, "pad", netIndex);
    }
    if (Entity* e = m_doc->entity(id)) {
        e->setExtraValue(QStringLiteral("pcb.comp"), ref);
        e->setExtraValue(QStringLiteral("pcb.pad"), padName);
        // The per-layer table, when the record states one that DIFFERS from the
        // drawn size. An all-equal table is not written: it would be the same
        // pad stored twice and would move the board's digest for nothing.
        pcb::setPadStack(*e, stack);
    }
    return id;
}

// ---------------------------------------------------------------- mask openings
//
// PCB-IMPORT-PASTE (t_20b36d33). A .PcbDoc stores no paste and no solder-mask
// object: Altium DERIVES both openings from the pad, as `pad size +
// 2 x expansion`, same shape and rotation. The reader produced nothing for
// those layers, so `PCB_Paste_Top` of S5M0PCBA1 carried its 4 Regions6 regions
// and none of the pad openings — and exporting a mask layer stayed near empty
// whatever the writer did.
//
// MEASURED, not supposed — the file states the fields and the kit's own Gerbers
// count the answer. Pads6 sub-record 5, offsets cross-read with KiCad 9's
// altium_parser_pcb.cpp (APAD6):
//   +86   paste mask expansion, MANUAL, i32 in 1/10 000 mil
//   +90   solder mask expansion, manual, same unit
//   +101  paste mask mode: 0 none, 1 rule, 2 manual
//   +102  solder mask mode
// and the board-wide expansion is a design rule, not a constant of ours:
// Rules6 `PasteMaskExpansion EXPANSION=0mil` and `SolderMaskExpansion
// EXPANSION=4mil` on S5M0PCBA1 (both ENABLED, scope All/All) — resolved through
// the same DesignRuleSet the DRC uses, so a SCOPED rule is honoured per pad.
//
// The four counts agree with the kit on BOTH reference boards (2026-11-30):
//   S5M0PCBA1  paste top 114 = .GTP 114 · paste bottom 18 = .GBP 18
//              solder top 184 = .GTS 184 · solder bottom  87 = .GBS 87
//   S5M0PCBB1  88 / 83 / 140 / 135, the same four reference layers.
// Two facts those counts pin, and neither is a guess:
//   * paste belongs to a pad PLACED ON A SIDE: the 69 pads on the multi-layer
//     code 74 of S5M0PCBA1 produce no paste flash, while their solder-mask
//     opening exists on both sides (184 = 115 + 69, 87 = 18 + 69);
//   * a MANUAL expansion can cancel the opening: one pad of S5M0PCBA1 states
//     -3.9999996 mm on a 0.9 mm pad, and the kit's .GTP carries 114 flashes for
//     the 115 pads that carry the paste layer. It is counted, not dropped in
//     silence.
//
// WHERE THE OPENING IS BUILT, AND WHY NOT HERE. The reader RESOLVES the
// expansion (it is the one holding the design rules) and writes it on the pad
// as `pcb.mask.paste` / `pcb.mask.solder` — a length in mm, or "none". The
// OPENING ITSELF is built by the Gerber writer, as a projection of the pads,
// for the same reason a through pad's copper is projected onto every copper
// layer instead of being copied into the document (PCB-EXPORT-PAD): derived
// geometry must not be able to disagree with the pad it comes from. Measured,
// not argued — materializing the openings as entities left those of a
// REPOSITIONed part behind, and the round-trip case that re-reads a written
// board caught the two documents diverging (test `pcbdoc write on
// S5M0PCBA1: a REPOSITION ...`, 2026-11-30).
double Reader::maskRuleMm(const char* kind, const QString& component, int layerCode,
                          bool* found) const
{
    pcb::ScopeSubject subject;
    subject.component = component;
    subject.isPad = true;
    subject.layer = layerCode;
    const pcb::RuleResolution res = m_rules.resolve(QString::fromLatin1(kind), subject);
    *found = res.found;
    if (!res.found)
        return 0.0;
    const pcb::DesignRule* rule = m_rules.byName(res.ruleName);
    return rule ? rule->mm(QStringLiteral("EXPANSION"), 0.0) : 0.0;
}

void Reader::attachMaskOpenings(EntityId id, const Vec2d& size, int padLayer, const QString& ref,
                                const QString& padName, const QByteArray& sub5)
{
    Entity* e = m_doc->entity(id);
    if (!e)
        return;
    // The mask fields of sub-record 5 live past byte 102. A shorter record is a
    // pad this reader draws at its top-layer size only (said elsewhere), and it
    // states no opening: no tag, and the export draws none — the state of the
    // world before this card, never a guess.
    if (sub5.size() < 103)
        return;
    constexpr int kNone = 0, kRule = 1, kManual = 2;
    const int pasteMode = uchar(sub5.at(101));
    const int solderMode = uchar(sub5.at(102));
    const double pasteManual = double(s32(sub5, 86)) * kUnitMm;
    const double solderManual = double(s32(sub5, 90)) * kUnitMm;

    const bool onTop = padLayer == 1;
    const bool onBottom = padLayer == 32;
    const bool through = padLayer == 74;
    if (!onTop && !onBottom && !through) {
        // An inner-layer pad has no paste and no mask opening on a side this
        // model draws. Named rather than guessed at.
        warn(QStringLiteral("Pads6: pad %1 sits on layer %2, which is neither a side (1/32) "
                            "nor the multi-layer code 74 — no mask opening is derived for it")
                 .arg(padName)
                 .arg(padLayer));
        return;
    }

    // -> "none", or the expansion in mm, with the file's own cancellation rule.
    const auto resolve = [&](const char* ruleKind, int mode, double manual) {
        if (mode == kNone)
            return QStringLiteral("none");
        double expansion = manual;
        if (mode == kRule) {
            bool found = false;
            expansion = maskRuleMm(ruleKind, ref, padLayer, &found);
            if (!found)
                m_res->stats.maskRuleMisses += 1;
        } else if (mode != kManual) {
            // A mode this reader does not know: named, and the opening is the
            // pad's own size rather than an invented expansion.
            warn(QStringLiteral("Pads6: pad %1 states mask expansion mode %2, which this reader "
                                "does not know (0 none, 1 rule, 2 manual) — the opening is drawn "
                                "at the pad's own size")
                     .arg(padName)
                     .arg(mode));
            expansion = 0.0;
        }
        if (size.x + 2.0 * expansion <= 0.0 || size.y + 2.0 * expansion <= 0.0) {
            m_res->stats.maskOpeningsDropped += 1;
            return QStringLiteral("none");
        }
        return QString::number(expansion, 'g', 12);
    };

    const QString paste = (onTop || onBottom)
                              ? resolve("PasteMaskExpansion", pasteMode, pasteManual)
                              : QStringLiteral("none");
    const QString solder = resolve("SolderMaskExpansion", solderMode, solderManual);
    e->setExtraValue(QStringLiteral("pcb.mask.paste"), paste);
    e->setExtraValue(QStringLiteral("pcb.mask.solder"), solder);
    // The mask layers the openings live on must EXIST in the document, or a kit
    // export would have no .GTP/.GBP/.GTS/.GBS to write at all: the CAM writes one
    // file per document layer, and a board whose paste openings the reader used to
    // skip carried no paste-bottom or solder layer whatsoever.
    if (paste != QLatin1String("none"))
        layerFor(onTop ? 35 : 36);
    if (solder != QLatin1String("none")) {
        if (onTop || through)
            layerFor(37);
        if (onBottom || through)
            layerFor(38);
    }
    if (paste != QLatin1String("none"))
        m_res->stats.pasteOpenings += 1;
    if (solder != QLatin1String("none"))
        m_res->stats.solderOpenings += 1;
}

void Reader::addArc(const QByteArray& sub, int layer, int netIndex)
{
    const Vec2d center = pointMm(sub, 13);
    const double radius = rd32(sub, 21) * kUnitMm;
    // Angles are DEGREES in the file, counter-clockwise; a record whose end
    // equals its start (0 .. 360) is a FULL circle. Proof, not convention: all
    // 23 arcs of S5M0PCBA1 read (0, 360), and the .GTO/.GBO plot each of them as
    // a complete round outline. Read as radians, a 0..360 record means 360 rad
    // = 57 turns, which draws a star inside the circle instead of the circle.
    const double a0 = f64(sub, 25) * M_PI / 180.0;
    const double a1 = f64(sub, 33) * M_PI / 180.0;
    const double width = rd32(sub, 41) * kUnitMm;
    if (radius <= 0.0)
        return;
    double sweep = a1 - a0;
    while (sweep <= 0.0)
        sweep += 2.0 * M_PI;
    // Declared approximation: an arc becomes a 16-segment polyline.
    constexpr int kSegments = 16;
    std::vector<Vec2d> pts;
    pts.reserve(kSegments + 1);
    for (int i = 0; i <= kSegments; ++i) {
        const double a = a0 + sweep * double(i) / double(kSegments);
        pts.push_back(Vec2d{center.x + radius * std::cos(a), center.y + radius * std::sin(a)});
    }
    addStroke(pts, false, width, layer, "arc", netIndex);
}

// ------------------------------------------------------------------ streams

void Reader::nets(const QByteArray& data)
{
    QVector<QByteArray> recs;
    if (!asciiRecords(data, recs)) {
        warn(QStringLiteral("Nets6: record framing does not land on the stream size — "
                            "nets are not read"));
        return;
    }
    for (const QByteArray& r : recs)
        m_netNames.append(recordProps(r).value(QStringLiteral("NAME")));
    m_res->stats.nets = m_netNames.size();
}

void Reader::components(const QByteArray& data)
{
    QVector<QByteArray> recs;
    if (!asciiRecords(data, recs)) {
        warn(QStringLiteral("Components6: record framing does not land on the stream size — "
                            "components are not read"));
        return;
    }
    for (const QByteArray& r : recs) {
        const QHash<QString, QString> kv = recordProps(r);
        Comp c;
        c.designator = kv.value(QStringLiteral("SOURCEDESIGNATOR"));
        c.pattern = kv.value(QStringLiteral("PATTERN"));
        c.pos = Vec2d{lengthMm(kv.value(QStringLiteral("X"))),
                      lengthMm(kv.value(QStringLiteral("Y")))};
        c.rotation = kv.value(QStringLiteral("ROTATION")).toDouble() * M_PI / 180.0;
        const QString ly = kv.value(QStringLiteral("LAYER")).toUpper();
        c.layer = ly == QLatin1String("BOTTOM") ? 32 : 1;
        m_comps.append(c);
    }
    m_res->stats.components = m_comps.size();
}

// Texts6: u8 record type 5, then TWO length-prefixed sub-records.
//
//   sub-record 1  layer (u8 at 0), component index (u16 at 7; 0xFFFF = free
//                 text), absolute position (2 x int32 at 13), height (int32 at
//                 21), stroke font (u16 at 25), rotation (double at 27),
//                 mirrored (u8 at 35), stroke width (int32 at 36); from byte
//                 40 in the 240-byte form used by both S5M0 boards: isComment
//                 (40), isDesignator (41).
//   sub-record 2  legacy 8-bit string: u8 length, then the characters.
//
// Every field below was measured on the two S5M0 boards (98 records on
// PCBA1, 49 designators + 49 comments, all attached to a component):
//   * X/Y are ABSOLUTE (x 85.6..174.6 mm, y 5.2..60.6 on a board that spans
//     85..175 by 30..80) — NOT relative to the component;
//   * they anchor the LOWER-LEFT corner of the ink block: on the 43 records
//     whose ink the plotter draws clear of any neighbour, the ink's min corner
//     lands on X/Y within 0.00 mm (median) and 0.79 mm (max, a glyph with a
//     left side bearing);
//   * `height` is the cap height in mm (0.7 / 0.8 / 1.524 on these boards) and
//     `rotation` is in DEGREES counter-clockwise, which is what the earlier
//     reader got wrong twice: it drew every designator at the component origin,
//     at a fixed 1.5 mm, unrotated, on layer 33 whatever the record said.
void Reader::texts(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        const int type = uchar(data.at(off));
        off += 1;
        if (type != 5) {
            warn(QStringLiteral("Texts6: unexpected record type %1 at offset %2 — texts "
                                "after it are not read")
                     .arg(type)
                     .arg(off - 1));
            m_res->stats.skipped += 1;
            return;
        }
        QByteArray sub1, sub2;
        if (!takeSub(data, off, sub1) || !takeSub(data, off, sub2)) {
            warn(QStringLiteral("Texts6: truncated text record at offset %1").arg(off));
            return;
        }
        if (sub1.size() < 40) {
            warn(QStringLiteral("Texts6: text sub-record is %1 bytes (at least 40 needed) — "
                                "text skipped")
                     .arg(sub1.size()));
            m_res->stats.skipped += 1;
            continue;
        }
        const int layer = uchar(sub1.at(0));
        const int comp = rd16(sub1, 7);
        const Vec2d pos = pointMm(sub1, 13);
        const double height = std::abs(s32(sub1, 21)) * kUnitMm;
        const double rotation = f64(sub1, 27) * M_PI / 180.0;
        const bool mirrored = uchar(sub1.at(35)) != 0;

        QString text;
        if (!sub2.isEmpty()) {
            const int n = std::min(int(uchar(sub2.at(0))), int(sub2.size()) - 1);
            text = QString::fromLatin1(sub2.mid(1, std::max(0, n)));
        }
        if (text.isEmpty() || height <= 0.0) {
            m_res->stats.skipped += 1;
            continue;
        }
        const bool isDesignator = sub1.size() >= 123 && uchar(sub1.at(41)) != 0;
        const bool isComment = sub1.size() >= 123 && uchar(sub1.at(40)) != 0;
        const char* role = isDesignator ? "designator" : (isComment ? "comment" : "text");

        auto t = std::make_unique<TextEntity>(pos, height, rotation, text);
        const EntityId id = add(std::move(t), layer, role, -1);
        if (Entity* e = m_doc->entity(id)) {
            if (comp >= 0 && comp < m_comps.size())
                e->setExtraValue(QStringLiteral("pcb.comp"), m_comps.at(comp).designator);
            e->setExtraValue(QStringLiteral("pcb.text"),
                             isDesignator ? QStringLiteral("designator")
                                          : (isComment ? QStringLiteral("comment")
                                                       : QStringLiteral("free")));
            if (mirrored)
                e->setExtraValue(QStringLiteral("pcb.mirrored"), true);
        }
        m_res->stats.texts += 1;
        if (mirrored)
            m_res->stats.textsMirrored += 1;
    }
}

void Reader::polygons(const QByteArray& data)
{
    QVector<QByteArray> recs;
    if (!asciiRecords(data, recs)) {
        warn(QStringLiteral("Polygons6: record framing does not land on the stream size — "
                            "polygon pours are not attributed to a net"));
        return;
    }
    PcbDocStats& st = m_res->stats;
    for (const QByteArray& r : recs) {
        const QHash<QString, QString> kv = recordProps(r);
        Polygon p;
        p.name = polygonName(kv.value(QStringLiteral("NAME")));
        p.net = kv.value(QStringLiteral("NET")).toInt();
        const QString ly = kv.value(QStringLiteral("LAYER")).toUpper();
        p.layer = ly == QLatin1String("BOTTOM") ? 32 : 1;

        // THE OUTLINE IS IN THE RECORD, in clear: VX0|VY0|KIND0|VX1|… in mil
        // (Altium writes the suffix on every geometry field) and KINDn = 0 for a
        // straight segment n→n+1. It was thrown away here until A4, which is why
        // the editor could say "their outline lives in Polygons6, which this
        // document does not carry" — it did carry it, nobody read it.
        for (int i = 0;; ++i) {
            const QString kx = QStringLiteral("VX%1").arg(i);
            if (!kv.contains(kx))
                break;
            const QString ky = QStringLiteral("VY%1").arg(i);
            if (!kv.contains(ky)) {
                warn(QStringLiteral("Polygons6: '%1' states VX%2 without VY%2 — its outline stops "
                                    "at %3 vertex/vertices")
                         .arg(p.name)
                         .arg(i)
                         .arg(p.contour.size()));
                break;
            }
            if (kv.value(QStringLiteral("KIND%1").arg(i)).toInt() != 0)
                ++p.arcs;
            p.contour.push_back(Vec2d{lengthMm(kv.value(kx)), lengthMm(kv.value(ky))});
        }
        p.vertices = int(p.contour.size());
        // The file CLOSES the ring by repeating its first vertex (VX12 == VX0 on
        // S5M0PCBA1); a `Ring` does not (pcb/Polygon.h:51). Dropping it here is
        // what makes the ring the same object whichever side wrote it.
        if (p.contour.size() >= 2 && std::abs(p.contour.front().x - p.contour.back().x) <= kSamePointMm
            && std::abs(p.contour.front().y - p.contour.back().y) <= kSamePointMm)
            p.contour.pop_back();

        // An arc cannot be carried: `Ring` is points. Refuse the whole outline by
        // name rather than draw a chord through the curve — the fill stays the
        // file's, which is the honest outcome.
        if (p.arcs > 0) {
            warn(QStringLiteral("Polygons6: '%1' states %2 arc segment(s) — its outline is not a "
                                "ring of straight lines, so no contour is attached (the fill of "
                                "that pour is kept as the file states it)")
                     .arg(p.name)
                     .arg(p.arcs));
            st.polygonArcs += 1;
            p.contour.clear();
        } else if (!p.contour.empty() && p.contour.size() < 3) {
            warn(QStringLiteral("Polygons6: '%1' outlines %2 vertex/vertices after the closing one "
                                "(3 needed) — no contour is attached")
                     .arg(p.name)
                     .arg(p.contour.size()));
            p.contour.clear();
        } else if (!p.contour.empty()) {
            p.zone = QStringLiteral("Z%1").arg(++m_zoneSeq);
            st.polygonContours += 1;
        }
        m_polygons.append(std::move(p));
    }
    st.polygons = m_polygons.size();
}

// Classes6: the same frame as Nets6 — u32 length, then the ASCII record.
void Reader::classes(const QByteArray& data)
{
    QVector<QByteArray> recs;
    if (!asciiRecords(data, recs)) {
        warn(QStringLiteral("Classes6: record framing does not land on the stream size — "
                            "classes are not read"));
        return;
    }
    // Keys this model does not interpret are named once, not swallowed.
    QStringList unknownKeys;
    const auto isMemberKey = [](const QString& k) {
        if (k.size() < 2 || k.at(0) != QLatin1Char('M'))
            return false;
        for (int i = 1; i < k.size(); ++i)
            if (!k.at(i).isDigit())
                return false;
        return true;
    };
    for (const QByteArray& r : recs) {
        pcb::NetClass c;
        for (const auto& kv : orderedProps(r)) {
            const QString& key = kv.first;
            const QString& value = kv.second;
            if (key == QLatin1String("NAME")) {
                c.name = value;
            } else if (key == QLatin1String("KIND")) {
                c.code = value.toInt();
                c.kind = pcb::classKindFromCode(c.code);
            } else if (key == QLatin1String("SUPERCLASS")) {
                c.superClass = value.compare(QLatin1String("TRUE"), Qt::CaseInsensitive) == 0;
            } else if (key == QLatin1String("AUTOGENERATEDCLASS")) {
                c.autoGenerated = value.compare(QLatin1String("TRUE"), Qt::CaseInsensitive) == 0;
            } else if (key == QLatin1String("AUTOGENERATEDCLASSKIND")) {
                c.autoKind = value.toInt();
            } else if (isMemberKey(key)) {
                // M0, M1, ... in file order: the class membership.
                c.members.append(value);
            } else if (key != QLatin1String("SELECTION") && key != QLatin1String("LAYER")
                       && key != QLatin1String("LOCKED") && key != QLatin1String("POLYGONOUTLINE")
                       && key != QLatin1String("USERROUTED") && key != QLatin1String("KEEPOUT")
                       && key != QLatin1String("UNIONINDEX") && key != QLatin1String("SELECTED")
                       && key != QLatin1String("SCHAUTOGENERATEDCLUSTER")
                       && key != QLatin1String("UNIQUEID") && !unknownKeys.contains(key)) {
                unknownKeys.append(key);
            }
        }
        m_classes.classes.push_back(std::move(c));
    }
    if (!unknownKeys.isEmpty())
        warn(QStringLiteral("Classes6: key(s) this reader does not interpret, kept out of the "
                            "model: %1")
                 .arg(unknownKeys.join(QStringLiteral(", "))));

    PcbDocStats& st = m_res->stats;
    st.classes = m_classes.size();
    st.netClasses = m_classes.countOf(pcb::ClassKind::Net);
    for (const pcb::NetClass& c : m_classes.classes) {
        if (c.superClass)
            st.superClasses += 1;
        if (c.autoGenerated)
            st.autoClasses += 1;
    }
}

// Rules6: a u16 RECORD TAG, then the u32 length, then the ASCII record. The tag
// differs from rule to rule (0x00 Clearance, 0x02 Width, 0x0f ShortCircuit, ...)
// and is kept, because it is the only per-record type the stream carries.
void Reader::rules(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        if (off + 6 > data.size()) {
            warn(QStringLiteral("Rules6: %1 trailing byte(s) after the last rule — no rule is "
                                "read from an incomplete header")
                     .arg(data.size() - off));
            break;
        }
        const int tag = int(rd16(data, off));
        const int len = int(rd32(data, off + 2));
        off += 6;
        if (len <= 0 || len > data.size() - off) {
            warn(QStringLiteral("Rules6: rule length %1 at offset %2 overruns the stream "
                                "(%3 bytes) — rules after it are not read")
                     .arg(len)
                     .arg(off - 6)
                     .arg(data.size()));
            return;
        }
        const QByteArray rec = data.mid(off, len);
        off += len;

        pcb::DesignRule r;
        r.recordTag = tag;
        for (const auto& kv : orderedProps(rec)) {
            const QString& key = kv.first;
            const QString& value = kv.second;
            if (key == QLatin1String("RULEKIND")) {
                r.kind = value;
            } else if (key == QLatin1String("NAME")) {
                r.name = value;
            } else if (key == QLatin1String("ENABLED")) {
                r.enabled = value.compare(QLatin1String("TRUE"), Qt::CaseInsensitive) == 0;
            } else if (key == QLatin1String("PRIORITY")) {
                r.priority = value.toInt();
            } else if (key == QLatin1String("NETSCOPE")) {
                r.netScope = value;
            } else if (key == QLatin1String("SCOPE1EXPRESSION")) {
                r.scope1 = value;
            } else if (key == QLatin1String("SCOPE2EXPRESSION")) {
                r.scope2 = value;
            } else if (key == QLatin1String("LAYERKIND")) {
                r.layerKind = value;
            } else if (key == QLatin1String("LAYER")) {
                r.layerName = value;
            } else if (key == QLatin1String("UNIQUEID")) {
                r.uniqueId = value;
            } else if (key == QLatin1String("COMMENT")) {
                r.comment = value;
            } else if (!pcb::isDesignRuleCommonKey(key)) {
                r.params.push_back(pcb::makeRuleParam(key, value));
            }
        }
        if (r.kind.isEmpty()) {
            warn(QStringLiteral("Rules6: record without a RULEKIND at offset %1 — not modelled")
                     .arg(off - len - 6));
            m_res->stats.skipped += 1;
            continue;
        }
        m_rules.rules.push_back(std::move(r));
    }
    // Landing exactly on the stream size is the proof the framing is right.
    if (off != data.size())
        warn(QStringLiteral("Rules6: record framing does not land on the stream size (%1 of %2 "
                            "bytes read)")
                 .arg(off)
                 .arg(data.size()));

    m_res->stats.rules = m_rules.size();
    m_res->stats.ruleKinds = m_rules.kindCounts();
}

// ---------------------------------------------------------------- the drill
//
// LIB-12 (t_f3ee8c9f). The hole of a pad and of a via IS in the file, and until
// this card the reader walked past it — so PCB3D extruded pads and vias SOLID and
// its copper was an upper bound wherever a hole is. Two offsets, MEASURED and not
// supposed:
//
//   Pads6 sub-record 5, +45   hole diameter, i32 in 1/10 000 mil (2.54e-5 mm).
//                             Cross-read with KiCad 9's altium_parser_pcb.cpp
//                             (APAD6: topsize +21, midsize +29, botsize +37,
//                             holesize +45, topshape +49, direction +52).
//   Vias6  sub-record 1, +25  the same unit. KiCad's AVIA6 reads position +13,
//                             diameter +21, holesize +25, layer_start +29,
//                             layer_end +30 — the only 4 free bytes between the
//                             diameter and the two layer bytes, exactly as the
//                             record's own size says.
//
// AND THE FILE PRINTS THE ANSWER ITSELF: `S5M0PCBA1.DRR` / `S5M0PCBB1.DRR`, the
// NC-drill report of the same board, tabulates every tool and its hole count.
// The histogram read at those offsets matches it TOOL BY TOOL, on BOTH boards
// (2026-12-02):
//   S5M0PCBA1  0.3×64  0.3048×49  0.7×4  0.78×36  0.9×18  1.02×3  2.3×4
//              2.4×2 (NPTH)  4.5×2  = 182 holes = 69 drilled pads + 113 vias
//   S5M0PCBB1  0.3×58  0.3048×220  1.0×4  1.02×30  1.5×6  2.0×4  2.3×4
//              3.0×4 (NPTH)          = 330 holes = 52 drilled pads + 278 vias
// and the .DRR's own "Totals" line says 182 and 330. The ASCII `.TXT` next to it
// lists fewer hits (176 / 281) — it drops coincident drill hits; the report is
// the table that agrees with the document, object for object.
//
// WHAT IS WRITTEN AND WHERE. The diameter goes on the entity as `pcb.drill` (mm),
// the key `pcb/Copper3d.cpp` already cuts with (it honours it on a pad and on a
// via alike, subtracting pi r^2 x the object's z-span). A pad that states 0 (an
// SMD pad) and a via that states 0 carry NO key: "no hole" is the absence of a
// statement, not a zero-length drill.
//
// WHAT IS NOT PORTED, and said out loud: the hole is taken as its DIAMETER. A
// SLOTTED hole (its shape lives in Pads6 sub-record 6, which this reader only
// opens for the per-layer size table) would be a stadium, not a circle; both
// reference boards state Round holes only — their .DRR says so per tool.
void Reader::pads(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        const int type = uchar(data.at(off));
        off += 1;
        if (type != 2) {
            warn(QStringLiteral("Pads6: unexpected record type %1 at offset %2 — "
                                "pads after it are not read")
                     .arg(type)
                     .arg(off - 1));
            m_res->stats.skipped += 1;
            return;
        }
        QByteArray sub1, sub2, sub3, sub4, sub5, sub6;
        if (!takeSub(data, off, sub1) || !takeSub(data, off, sub2) || !takeSub(data, off, sub3)
            || !takeSub(data, off, sub4) || !takeSub(data, off, sub5)
            || !takeSub(data, off, sub6)) {
            warn(QStringLiteral("Pads6: truncated pad record at offset %1").arg(off));
            return;
        }
        m_res->stats.pads += 1;
        if (sub5.size() < 49) {
            warn(QStringLiteral("Pads6: pad sub-record 5 is %1 bytes (at least 49 needed) — "
                                "pad skipped")
                     .arg(sub5.size()));
            m_res->stats.skipped += 1;
            continue;
        }
        // Pad designator: sub-record 1 is u8 length + characters.
        QString padName;
        if (!sub1.isEmpty()) {
            const int n = std::min(int(uchar(sub1.at(0))), int(sub1.size()) - 1);
            padName = QString::fromLatin1(sub1.mid(1, std::max(0, n)));
        }
        const int layer = uchar(sub5.at(0));
        const int net = rd16(sub5, 3);
        const int comp = rd16(sub5, 7);
        const Vec2d pos = pointMm(sub5, 13);
        const Vec2d topSize{s32(sub5, 21) * kUnitMm, s32(sub5, 25) * kUnitMm};
        // The hole, at the offset the comment above measures (+45, between
        // `botsize` +37 and `topshape` +49). 0 = an SMD pad: no statement.
        const double drill = double(s32(sub5, 45)) * kUnitMm;
        const int shape = uchar(sub5.at(49));
        const double rotation = sub5.size() >= 60 ? f64(sub5, 52) * M_PI / 180.0 : 0.0;

        if (net == kNoNet)
            m_res->stats.padsWithoutNet += 1;

        // The per-layer table (M9). Read for every pad, kept only when it says
        // something the drawing does not: see PcbDocPadStack.h for the layout
        // and for what is measured on the two reference boards.
        const io::PadStackRead table = io::readPadStackTable(sub5, sub6, kUnitMm);
        if (table.unreadable) {
            warn(QStringLiteral("Pads6: pad %1: %2 — the pad is drawn at its top-layer size, its "
                                "per-layer table is DROPPED (a refusal, not a silent read)")
                     .arg(padName, table.error));
            m_res->stats.padStacksUnreadable += 1;
        } else if (!table.error.isEmpty()) {
            warn(QStringLiteral("Pads6: pad %1: %2").arg(padName, table.error));
        }
        if (table.hasInnerTable)
            m_res->stats.padInnerTables += 1;
        if (table.shapeDiffers)
            m_res->stats.padShapeDiffs += 1;
        if (!table.stack.empty())
            m_res->stats.padStacks += 1;

        const EntityId padId =
            addPad(pos, topSize, rotation, shape, layer, net, comp, padName, table.stack);
        // LIB-12: the hole the record states, in mm, on the pad itself. A pad
        // that states none carries no key — see "the drill" above.
        if (drill > 0.0) {
            if (Entity* e = m_doc->entity(padId))
                e->setExtraValue(QStringLiteral("pcb.drill"), drill);
            m_res->stats.padsWithDrill += 1;
        }
        // t_20b36d33: the pad also CARRIES its paste and solder-mask openings —
        // Altium derives them, the file states the modes and the expansions.
        attachMaskOpenings(padId, topSize, layer, designatorOf(comp), padName, sub5);
    }

    // The per-layer table, said out loud once per import: what was applied and
    // what was only counted. A silence here would be the gap this card closes.
    if (m_res->stats.padShapeDiffs > 0)
        warn(QStringLiteral("Pads6: %1 pad(s) state a different SHAPE per layer "
                            "(inner_shape/alt_shape). The per-layer DIMENSIONS are read and applied; "
                            "the shapes are counted and not — a pad stack here carries dimensions")
                 .arg(m_res->stats.padShapeDiffs));
    if (m_res->stats.padInnerTables > 0 && m_res->stats.padStacks == 0)
        warn(QStringLiteral("Pads6: %1 pad(s) carry the 29-layer size table and every one of them "
                            "repeats the drawn size — nothing is written to the document (a table "
                            "that says what the drawing says is not information)")
                 .arg(m_res->stats.padInnerTables));
    if (m_res->stats.padStacks > 0)
        warn(QStringLiteral("Pads6: %1 pad(s) state a copper size that differs per layer; it is kept "
                            "on the pad (`pcb.padstack`) and PCBDRC measures each layer's copper")
                 .arg(m_res->stats.padStacks));
    if (m_res->stats.pasteOpenings > 0 || m_res->stats.solderOpenings > 0)
        warn(QStringLiteral("Pads6: %1 paste and %2 solder-mask opening(s) resolved from the pads "
                            "(pad size + 2 x the board's mask rule) and written on the pad as "
                            "`pcb.mask.paste` / `pcb.mask.solder`; the CAM builds the opening "
                            "when a mask layer is exported, as it projects a through pad's copper")
                 .arg(m_res->stats.pasteOpenings)
                 .arg(m_res->stats.solderOpenings));
    if (m_res->stats.maskOpeningsDropped > 0)
        warn(QStringLiteral("Pads6: %1 mask opening(s) cancelled by the pad's own MANUAL expansion "
                            "(S5M0PCBA1 does this on one pad, at -3.9999996 mm, and its own .GTP "
                            "carries one flash fewer than it has top-side pads)")
                 .arg(m_res->stats.maskOpeningsDropped));
    if (m_res->stats.maskRuleMisses > 0)
        warn(QStringLiteral("Pads6: %1 mask opening(s) resolved against a rule this board does not "
                            "state (mode = rule, no matching MaskExpansion rule in Rules6) — the "
                            "expansion is taken as 0 and the opening is the pad's own size")
                 .arg(m_res->stats.maskRuleMisses));
    // LIB-12: the drill, said out loud once. The count is the pads the FILE
    // states a hole for; the others are SMD pads, which is not a gap.
    if (m_res->stats.padsWithDrill > 0)
        warn(QStringLiteral("Pads6: %1 pad(s) state a drill (sub-record 5, +45) — written on the pad "
                            "as `pcb.drill` (mm) and CUT by PCB3D's copper; the %2 pad(s) that state "
                            "none are the surface-mount ones")
                 .arg(m_res->stats.padsWithDrill)
                 .arg(m_res->stats.pads - m_res->stats.padsWithDrill));
}

void Reader::tracks(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        const int type = uchar(data.at(off));
        off += 1;
        QByteArray sub;
        if (!takeSub(data, off, sub)) {
            warn(QStringLiteral("Tracks6: truncated record at offset %1").arg(off));
            return;
        }
        if (sub.size() < 33) {
            warn(QStringLiteral("Tracks6: track sub-record is %1 bytes (at least 33 needed)")
                     .arg(sub.size()));
            m_res->stats.skipped += 1;
            continue;
        }
        (void) type; // 4 for every track; region/pad records live in their own streams
        const int layer = uchar(sub.at(0));
        const int net = rd16(sub, 3);
        const Vec2d a = pointMm(sub, 13);
        const Vec2d b = pointMm(sub, 21);
        const double width = s32(sub, 29) * kUnitMm;
        m_res->stats.tracks += 1;
        if (net == kNoNet)
            m_res->stats.drawings += 1;
        else
            m_res->stats.tracksWithNet += 1;
        addStroke({a, b}, false, width, layer, "track", net);
    }
}

void Reader::arcs(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        off += 1; // record type 1
        QByteArray sub;
        if (!takeSub(data, off, sub)) {
            warn(QStringLiteral("Arcs6: truncated record at offset %1").arg(off));
            return;
        }
        if (sub.size() < 45) {
            warn(QStringLiteral("Arcs6: arc sub-record is %1 bytes (at least 45 needed)")
                     .arg(sub.size()));
            m_res->stats.skipped += 1;
            continue;
        }
        const int layer = uchar(sub.at(0));
        const int net = rd16(sub, 3);
        m_res->stats.arcs += 1;
        if (net == kNoNet)
            m_res->stats.drawings += 1;
        else
            m_res->stats.arcsWithNet += 1;
        addArc(sub, layer, net);
    }
}

void Reader::vias(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        off += 1; // record type 3
        QByteArray sub;
        if (!takeSub(data, off, sub)) {
            warn(QStringLiteral("Vias6: truncated record at offset %1").arg(off));
            return;
        }
        if (sub.size() < 31) {
            warn(QStringLiteral("Vias6: via sub-record is %1 bytes (at least 31 needed)")
                     .arg(sub.size()));
            m_res->stats.skipped += 1;
            continue;
        }
        const int net = rd16(sub, 3);
        const Vec2d pos = pointMm(sub, 13);
        const double diameter = s32(sub, 21) * kUnitMm;
        // LIB-12: the hole, at the offset the block above measures (+25, between
        // the diameter at +21 and the start layer at +29).
        const double drill = double(s32(sub, 25)) * kUnitMm;
        const int startLayer = uchar(sub.at(29));
        const int endLayer = uchar(sub.at(30));
        m_res->stats.vias += 1;
        if (net == kNoNet)
            m_res->stats.drawings += 1;
        else
            m_res->stats.viasWithNet += 1;
        // A via is a plated barrel: draw it on the layer it starts from, with
        // its outer diameter.
        const int layer = isCopper(startLayer) ? startLayer : 1;
        auto c = std::make_unique<CircleEntity>(pos, std::max(diameter, 0.05) / 2.0);
        const EntityId id = add(std::move(c), layer, "via", net);
        if (Entity* e = m_doc->entity(id)) {
            e->setExtraValue(QStringLiteral("pcb.via_layers"),
                             QStringLiteral("%1-%2").arg(startLayer).arg(endLayer));
            if (drill > 0.0) {
                e->setExtraValue(QStringLiteral("pcb.drill"), drill);
                m_res->stats.viasWithDrill += 1;
            }
        }
        if (net != kNoNet)
            noteBounds(pos);
    }
    // LIB-12: the drill of a via, said out loud once, with the count that states
    // none (a via the file gives no hole is a solid barrel, not a silent gap).
    if (m_res->stats.viasWithDrill > 0)
        warn(QStringLiteral("Vias6: %1 via(s) state a drill (sub-record 1, +25) — written on the via "
                            "as `pcb.drill` (mm) and CUT by PCB3D's copper, barrel included")
                 .arg(m_res->stats.viasWithDrill));
    if (m_res->stats.vias > m_res->stats.viasWithDrill)
        warn(QStringLiteral("Vias6: %1 via(s) state a 0 hole — they carry no `pcb.drill` and are "
                            "extruded SOLID, which is what the file says")
                 .arg(m_res->stats.vias - m_res->stats.viasWithDrill));
}

void Reader::fills(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        off += 1; // record type 6
        QByteArray sub;
        if (!takeSub(data, off, sub)) {
            warn(QStringLiteral("Fills6: truncated record at offset %1").arg(off));
            return;
        }
        if (sub.size() < 29) {
            warn(QStringLiteral("Fills6: fill sub-record is %1 bytes (at least 29 needed)")
                     .arg(sub.size()));
            m_res->stats.skipped += 1;
            continue;
        }
        const int layer = uchar(sub.at(0));
        const int net = rd16(sub, 3);
        const Vec2d p1 = pointMm(sub, 13);
        const Vec2d p2 = pointMm(sub, 21);
        const double rotation = sub.size() >= 37 ? f64(sub, 29) : 0.0;
        m_res->stats.fills += 1;
        if (net == kNoNet)
            m_res->stats.drawings += 1;
        else
            m_res->stats.fillsWithNet += 1;
        if (std::abs(rotation) > 1e-9)
            warn(QStringLiteral("Fills6: fill rotation %1 deg is not applied").arg(rotation));
        const double x0 = std::min(p1.x, p2.x), x1 = std::max(p1.x, p2.x);
        const double y0 = std::min(p1.y, p2.y), y1 = std::max(p1.y, p2.y);
        addStroke({{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}, true, 0.0, layer, "fill", net);
    }
}

void Reader::regions(const QByteArray& data)
{
    int off = 0;
    while (off < data.size()) {
        const int type = uchar(data.at(off));
        off += 1;
        QByteArray sub;
        if (!takeSub(data, off, sub)) {
            warn(QStringLiteral("Regions6: truncated record at offset %1").arg(off));
            return;
        }
        if (type != 11) {
            warn(QStringLiteral("Regions6: unexpected record type %1 — region skipped")
                     .arg(type));
            m_res->stats.skipped += 1;
            continue;
        }
        if (sub.size() < 22) {
            warn(QStringLiteral("Regions6: region sub-record is %1 bytes (at least 22 needed)")
                     .arg(sub.size()));
            m_res->stats.skipped += 1;
            continue;
        }
        const int layer = uchar(sub.at(0));
        const int ownNet = rd16(sub, 3);
        const int subPoly = rd16(sub, 5);
        const int holes = rd16(sub, 14);
        const int propsLen = int(rd32(sub, 18));
        int o = 22 + propsLen;
        if (propsLen < 0 || o > sub.size()) {
            warn(QStringLiteral("Regions6: region property block overruns its record"));
            m_res->stats.skipped += 1;
            continue;
        }
        // A polygon pour keeps its net on the Polygon record, not on the region
        // that draws it: the region points at it through SUBPOLYINDEX.
        int net = ownNet;
        if (subPoly != kNoIndex && subPoly < m_polygons.size())
            net = m_polygons.at(subPoly).net;

        const auto parts = [&](int count, QVector<std::vector<Vec2d>>& out) {
            for (int k = 0; k < count; ++k) {
                if (o + 4 > sub.size())
                    return false;
                const int n = int(rd32(sub, o));
                o += 4;
                if (n < 0 || o + n * 16 > sub.size())
                    return false;
                std::vector<Vec2d> pts;
                pts.reserve(size_t(std::max(0, n)));
                for (int i = 0; i < n; ++i) {
                    pts.push_back(Vec2d{f64(sub, o) * kUnitMm, f64(sub, o + 8) * kUnitMm});
                    o += 16;
                }
                out.push_back(std::move(pts));
            }
            return true;
        };
        QVector<std::vector<Vec2d>> rings;
        if (!parts(1 + holes, rings)) {
            warn(QStringLiteral("Regions6: region outline overruns its record"));
            m_res->stats.skipped += 1;
            continue;
        }
        m_res->stats.regions += 1;
        if (net == kNoNet)
            m_res->stats.drawings += 1;
        else
            m_res->stats.regionsWithNet += 1;
        // Rings are drawn as closed strokes: the outline first, then its holes
        // (a cut-out reads as a hole, which is what the file says it is). Only
        // the outline is a "region" for counting purposes — a pour with 171
        // holes is ONE copper object, not 172, and the copper counters have to
        // line up with the file's record counts.
        //
        // A record whose SUBPOLYINDEX names a Polygons6 record IS that pour's
        // fill: every entity of it is filed under the pour's zone name, and the
        // FIRST `region` carries the contour read from Polygons6 (A4). The fill
        // itself is untouched — these are tags, not geometry, which is why the
        // export still writes the source's Regions6 bytes unchanged.
        const bool fromPour = subPoly != kNoIndex && subPoly < m_polygons.size();
        for (int i = 0; i < rings.size(); ++i) {
            const EntityId id =
                addStroke(rings.at(i), true, 0.0, layer, i == 0 ? "region" : "region_hole", net);
            if (!fromPour || id == kInvalidEntityId)
                continue;
            Polygon& p = m_polygons[subPoly];
            if (p.zone.isEmpty())
                continue; // its record stated no ring this reader can carry
            Entity* e = m_doc->entity(id);
            if (!e)
                continue;
            e->setExtraValue(QStringLiteral("pcb.zone"), p.zone);
            e->setExtraValue(QStringLiteral("pcb.zone.imported"), true);
            if (i == 0 && !p.contourAttached) {
                QJsonArray ring;
                for (const Vec2d& v : p.contour)
                    ring.append(QJsonArray{v.x, v.y});
                e->setExtraValue(QStringLiteral("pcb.zone.contour"), ring);
                p.contourAttached = true;
            }
        }
    }
    for (const Polygon& p : m_polygons)
        if (p.contourAttached)
            m_res->stats.polygonsFiled += 1;
}

// LIB-8 — `Board6`: THE BOARD, not a drawing. Two facts a 3D substrate needs
// live only here (the pours of Regions6 delimit the copper, not the board): the
// CONTOUR, and the layer STACK that gives it a thickness.
//
// Read into the document's "pcb_board" design object, not into entities: an
// outline is not artwork — drawing it would put a new object on the board (and
// change every digest that counts entities), while a substrate is a VIEW of a
// contour the file already owns. Nothing here touches the drawing.
void Reader::board(const QByteArray& data)
{
    if (data.isEmpty()) {
        warn(QStringLiteral("Board6: the stream is empty — this board states no outline, and "
                            "PCB3D will refuse rather than invent a contour"));
        return;
    }
    const altium::Board6Info info = altium::readBoard6(data);
    for (const QString& w : info.warnings)
        warn(w);

    QJsonObject board;
    board.insert(QStringLiteral("version"), 1);

    if (info.outline.ok) {
        QJsonArray verts;
        for (const Vec2d& v : info.outline.vertices)
            verts.append(QJsonArray{v.x, v.y});
        QJsonObject outline{
            {QStringLiteral("source"), QStringLiteral("Board6")},
            {QStringLiteral("layer"), info.outline.layer},
            {QStringLiteral("vertices"), verts},
            {QStringLiteral("vertexCount"), int(info.outline.vertices.size())},
            {QStringLiteral("segments"), info.outline.segments},
            {QStringLiteral("arcs"), info.outline.arcs},
            {QStringLiteral("area"), info.outline.areaMm2},
            {QStringLiteral("bbox"),
             QJsonArray{info.outline.xMin, info.outline.yMin, info.outline.xMax,
                        info.outline.yMax}},
        };
        board.insert(QStringLiteral("outline"), outline);
        m_res->stats.boardOutlineVertices = int(info.outline.vertices.size());
        m_res->stats.boardOutlineArcs = info.outline.arcs;
    } else {
        warn(QStringLiteral("Board6: no outline carried — %1").arg(info.outline.error));
    }

    // The stack is kept even when the outline is not: it is what tells a
    // thickness, and a report must be able to quote it.
    QJsonArray layers;
    for (const altium::BoardStackLayer& l : info.stack) {
        layers.append(QJsonObject{
            {QStringLiteral("name"), l.name},
            {QStringLiteral("kind"), l.kind},
            {QStringLiteral("height"), l.heightMm},
            {QStringLiteral("material"), l.material},
        });
    }
    if (!info.stack.empty()) {
        board.insert(QStringLiteral("stack"),
                     QJsonObject{{QStringLiteral("source"), info.stackSource},
                                 {QStringLiteral("thickness"), info.stackThicknessMm},
                                 {QStringLiteral("layers"), layers}});
        m_res->stats.boardStackLayers = int(info.stack.size());
        m_res->stats.boardThicknessMm = info.stackThicknessMm;
    } else {
        warn(QStringLiteral("Board6: the board states no layer thickness — a substrate has no "
                            "height of its own to use (PCB3D falls back to its stated default)"));
    }
    if (board.contains(QStringLiteral("outline")) || board.contains(QStringLiteral("stack")))
        m_doc->setPcbBoard(board);
}


bool Reader::run(const altium::Cfb& cfb)
{
    if (!cfb.contains(QStringLiteral("Nets6/Data"))
        && !cfb.contains(QStringLiteral("Pads6/Data"))) {
        m_res->error = QStringLiteral("no PcbDoc streams (Nets6, Pads6) — this OLE2 document "
                                      "is not an Altium PCB");
        return false;
    }

    m_doc->beginTransaction(QStringLiteral("Import PcbDoc"));

    // Nets first: every pad and every copper record refers to a net by index.
    nets(cfb.stream(QStringLiteral("Nets6/Data")));
    classes(cfb.stream(QStringLiteral("Classes6/Data")));
    rules(cfb.stream(QStringLiteral("Rules6/Data")));
    polygons(cfb.stream(QStringLiteral("Polygons6/Data")));
    components(cfb.stream(QStringLiteral("Components6/Data")));
    texts(cfb.stream(QStringLiteral("Texts6/Data")));
    pads(cfb.stream(QStringLiteral("Pads6/Data")));
    tracks(cfb.stream(QStringLiteral("Tracks6/Data")));
    arcs(cfb.stream(QStringLiteral("Arcs6/Data")));
    vias(cfb.stream(QStringLiteral("Vias6/Data")));
    fills(cfb.stream(QStringLiteral("Fills6/Data")));
    regions(cfb.stream(QStringLiteral("Regions6/Data")));
    // LIB-8 — the board's own contour + stack. Read after the drawing so a
    // warning it appends is not lost, and never as entities.
    board(cfb.stream(QStringLiteral("Board6/Data")));

    m_res->stats.copperObjects = m_res->stats.tracksWithNet + m_res->stats.arcsWithNet
                                 + m_res->stats.viasWithNet + m_res->stats.fillsWithNet
                                 + m_res->stats.regionsWithNet;
    if (m_res->stats.textsMirrored > 0)
        warn(QStringLiteral("Texts6: %1 text(s) are mirrored in the file (bottom-overlay "
                            "artwork); position, rotation and height are applied, the mirror "
                            "itself is not represented — TextEntity carries no mirror flag")
                 .arg(m_res->stats.textsMirrored));
    m_doc->commitTransaction();

    // A board brings its own named layers: the constructor's empty "0" is
    // residue (same rule as a fab-kit import). Make the top copper current —
    // a PCB session starts on the top side, not on a phantom layer — then
    // drop "0" so the layer list IS the board stack and nothing else.
    if (const Layer* top = m_doc->layerByName(QStringLiteral("PCB_Cu_Top")))
        m_doc->setCurrentLayer(top->id);
    else if (!m_doc->layers().empty())
        m_doc->setCurrentLayer(m_doc->layers().front().id);
    m_doc->dropEmptyLayerZero();

    // The design model rides with the drawing: the .vkd keeps it as the
    // document's "pcb_design" meta object, so PCBRULES / PCBDRC work on a saved
    // board exactly as they work on the imported one.
    m_res->classSet = m_classes;
    m_res->ruleSet = m_rules;
    // The same rules, filed as ONE reusable, applied rule set: from here on
    // every rule of the board has a set it belongs to, and the flat `rules`
    // array an S6 build reads is the union of that set.
    pcb::RuleSet imported;
    imported.name = QString::fromLatin1(pcb::kAltiumImportSetName);
    imported.priority = 1;
    imported.applied = true;
    imported.source = QStringLiteral("Altium .PcbDoc: Rules6");
    imported.rules = m_rules;
    QString addError;
    if (!m_res->ruleLibrary.add(imported, &addError)) {
        m_res->warnings.append(
            QStringLiteral("design rules not filed under a rule set: %1").arg(addError));
    }
    m_doc->setPcbDesign(pcb::pcbDesignToJson(m_classes, m_res->ruleLibrary));

    // E2 — the component table. Components6 states what no entity tag can: the
    // FOOTPRINT (PATTERN) of a designator, its origin and its rotation. The
    // inspector reads it back; a document imported before this table existed
    // simply has none, and the inspector says "footprint unknown" instead of
    // guessing it from pad shapes.
    {
        QJsonArray comps;
        for (const Comp& c : m_comps) {
            QJsonObject row{
                {QStringLiteral("designator"), c.designator},
                {QStringLiteral("pattern"), c.pattern},
                {QStringLiteral("altiumLayer"), c.layer},
                {QStringLiteral("x"), c.pos.x},
                {QStringLiteral("y"), c.pos.y},
                {QStringLiteral("rotation"),
                 QString::number(c.rotation * 180.0 / M_PI, 'f', 4).toDouble()},
            };
            if (const auto it = m_layers.constFind(c.layer); it != m_layers.constEnd())
                if (const Layer* l = m_doc->layer(it.value()))
                    row[QStringLiteral("layer")] = l->name;
            comps.append(row);
        }
        if (!comps.isEmpty()) {
            m_doc->setPcbComponents(QJsonObject{
                {QStringLiteral("version"), 1},
                {QStringLiteral("components"), comps},
            });
        }
    }
    return true;
}

bool Reader::read(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        m_res->error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return false;
    }
    const QByteArray data = f.readAll();
    if (data.isEmpty()) {
        m_res->error = QStringLiteral("%1 is empty").arg(path);
        return false;
    }
    altium::Cfb cfb;
    QString error;
    if (!cfb.open(data, error)) {
        m_res->error = QStringLiteral("%1: %2").arg(path, error);
        return false;
    }
    // Provenance: the container this board came out of. EXPORTPCBDOC rewrites
    // that file, so the document has to remember which one it was — the path
    // travels in the .vkd ("pcb_source") and is never the save target.
    if (m_res->document)
        m_res->document->setPcbSource(QFileInfo(path).absoluteFilePath());
    return run(cfb);
}

} // namespace

bool looksLikePcbDoc(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = f.read(8);
    if (!altium::Cfb::looksLike(head))
        return false;
    const QByteArray all = f.readAll().prepend(head);
    altium::Cfb cfb;
    QString error;
    if (!cfb.open(all, error))
        return false;
    // The Altium PCB header says "PCB 6.0 Binary File" (or UTF-16 "PCB 5.0" in
    // the older FileHeader). A .SchDoc says "Schematic Capture", a .PcbLib says
    // "PCB Library" — both are refused here by name.
    const QByteArray six = cfb.stream(QStringLiteral("FileHeaderSix"));
    const QByteArray fh = cfb.stream(QStringLiteral("FileHeader"));
    const bool pcbHeader = six.contains("PCB ")
                           || fh.contains("P\x00C\x00B\x00");
    if (!pcbHeader)
        return false;
    if (six.contains("PCB Library") || fh.contains("P\x00C\x00B\x00 \x00L\x00i\x00b"))
        return false;
    return cfb.contains(QStringLiteral("Nets6/Data"))
           || cfb.contains(QStringLiteral("Pads6/Data"));
}

PcbDocImportResult importPcbDoc(const QString& path)
{
    PcbDocImportResult res;
    res.path = path;
    Reader reader(res);
    if (!reader.read(path))
        return res;
    res.ok = true;
    return res;
}

} // namespace viki
