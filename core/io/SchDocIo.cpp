#include "SchDocIo.h"

#include <algorithm>
#include <cmath>

#include <QFile>
#include <QHash>
#include <QVector>
#include <QtEndian>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"

// Altium Designer schematic (.SchDoc) reader — "S1, viewing-grade".
//
// Container: OLE2 compound document (MS-CFB). The schematic lives in the
// "FileHeader" stream as a flat sequence of property records. Two record
// framings are seen in the wild and both are supported:
//   A (AD 6 and later, this repo's corpus): u32 payload length, payload.
//   B (Protel and the published format description): u16 length, 0x00, type
//     byte, payload — the type byte repeats what RECORD= says inside.
// The payload is a pipe-separated key=value list in Windows-1252.
//
// Units: coordinates are integers in 1/100 inch = 0.254 mm, origin bottom-left,
// y growing upwards. Font SIZE_n is a line spacing in the same unit (SIZE=10
// means 100 mil); the em size a renderer wants is ~0.875 of it.
//
// Ownership: records are stored depth-first and OWNERINDEX references the
// zero-oriented implicit record number (record 0 is the sheet). In practice the
// corpus is one off (a record at file position N is referenced as N-1), so the
// lookups below accept both.
//
// Electrical ends: a pin's connection point is NOT LOCATION — it is
// LOCATION + direction(PINCONGLOMERATE & 3) * PINLENGTH. Measured on the real
// S5M0 sheets: 91 of 91 wire endpoints meet the shifted point and none meet
// LOCATION. A net builder must use the same rule.

namespace viki {
namespace {

constexpr double kUnitMm = 0.254;  // 1/100 inch
constexpr double kEmRatio = 0.875; // em size / line spacing
constexpr double kPinLineMm = 0.2; // pins carry no width in the file

// ---------------------------------------------------------------- byte helpers

quint16 rd16(const QByteArray& d, int o)
{
    if (o < 0 || o + 2 > d.size())
        return 0;
    return qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(d.constData()) + o);
}

quint32 rd32(const QByteArray& d, int o)
{
    if (o < 0 || o + 4 > d.size())
        return 0;
    return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(d.constData()) + o);
}

quint64 rd64(const QByteArray& d, int o)
{
    if (o < 0 || o + 8 > d.size())
        return 0;
    return qFromLittleEndian<quint64>(reinterpret_cast<const uchar*>(d.constData()) + o);
}

// Windows-1252 → QString. The C1 range is remapped to its printable Unicode
// points; everything else is Latin-1. No QTextCodec, no ICU: this file must
// read the same on every build.
QString cp1252(const QByteArray& b)
{
    static const ushort c1[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
    };
    QString out;
    out.reserve(b.size());
    for (const char ch : b) {
        const uchar u = uchar(ch);
        if (u == 0)
            continue; // record terminator
        out.append(QChar(u >= 0x80 && u <= 0x9F ? c1[u - 0x80] : u));
    }
    return out;
}

// ------------------------------------------------------- OLE2 compound file

struct DirEntry {
    QString name;
    int type = 0; // 0 unused, 1 storage, 2 stream, 5 root
    quint32 start = 0xFFFFFFFE;
    quint64 size = 0;
};

class Cfb {
public:
    static bool looksLike(const QByteArray& d)
    {
        static const uchar magic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
        if (d.size() < 8)
            return false;
        for (int i = 0; i < 8; ++i)
            if (uchar(d[i]) != magic[i])
                return false;
        return true;
    }

    bool open(const QByteArray& data, QString& error);
    bool contains(const QString& n) const { return m_streams.contains(n); }
    QByteArray stream(const QString& n) const { return m_streams.value(n); }

private:
    QByteArray sector(quint32 i) const
    {
        const qint64 off = 512 + qint64(i) * m_secSize;
        if (off < 0 || off >= m_data.size())
            return {};
        return m_data.mid(int(off), m_secSize);
    }
    QVector<quint32> chain(quint32 start) const
    {
        QVector<quint32> out;
        quint32 cur = start;
        while (cur < 0xFFFFFFFA && out.size() < 1 << 22) {
            out.append(cur);
            if (int(cur) >= m_fat.size())
                break;
            cur = m_fat[int(cur)];
        }
        return out;
    }
    QByteArray readStream(const DirEntry& e) const;

    QByteArray m_data;
    int m_secSize = 512;
    int m_miniSize = 64;
    quint32 m_cutoff = 4096;
    QVector<quint32> m_fat;
    QVector<quint32> m_miniFat;
    QByteArray m_miniStream;
    QHash<QString, QByteArray> m_streams;
};

bool Cfb::open(const QByteArray& data, QString& error)
{
    m_data = data;
    if (!looksLike(data) || data.size() < 512) {
        error = QStringLiteral("not an OLE2 compound document");
        return false;
    }
    const int shift = rd16(data, 0x1E);
    if (shift < 7 || shift > 12) {
        error = QStringLiteral("bad OLE sector size (2^%1)").arg(shift);
        return false;
    }
    m_secSize = 1 << shift;
    const int mshift = rd16(data, 0x20);
    m_miniSize = (mshift >= 2 && mshift <= 12) ? (1 << mshift) : 64;
    m_cutoff = rd32(data, 0x38);
    if (m_cutoff == 0)
        m_cutoff = 4096;

    const quint32 nFat = rd32(data, 0x2C);
    const quint32 dirStart = rd32(data, 0x30);
    const quint32 miniFatStart = rd32(data, 0x3C);
    const quint32 difatStart = rd32(data, 0x44);
    const quint32 nDifat = rd32(data, 0x48);

    // DIFAT: 109 header slots, then a chain of sectors.
    QVector<quint32> difat;
    difat.reserve(109 + int(nDifat) * (m_secSize / 4));
    for (int i = 0; i < 109; ++i)
        difat.append(rd32(data, 0x4C + 4 * i));
    quint32 d = difatStart;
    for (quint32 n = 0; n < nDifat && d < 0xFFFFFFFA; ++n) {
        const QByteArray s = sector(d);
        if (s.size() < m_secSize)
            break;
        for (int i = 0; i < m_secSize / 4 - 1; ++i)
            difat.append(rd32(s, 4 * i));
        d = rd32(s, m_secSize - 4);
    }

    int fatSectors = 0;
    for (const quint32 fs : difat) {
        if (nFat && fatSectors >= int(nFat))
            break;
        if (fs >= 0xFFFFFFFA)
            continue;
        const QByteArray s = sector(fs);
        if (s.size() < m_secSize)
            continue;
        ++fatSectors;
        for (int i = 0; i < m_secSize / 4; ++i)
            m_fat.append(rd32(s, 4 * i));
    }
    if (m_fat.isEmpty()) {
        error = QStringLiteral("empty OLE allocation table");
        return false;
    }

    QByteArray dir;
    for (const quint32 s : chain(dirStart))
        dir += sector(s);
    if (dir.isEmpty()) {
        error = QStringLiteral("empty OLE directory");
        return false;
    }

    QVector<DirEntry> entries;
    for (int o = 0; o + 128 <= dir.size(); o += 128) {
        DirEntry e;
        const int nameLen = rd16(dir, o + 64);
        e.type = uchar(dir[o + 66]);
        e.start = rd32(dir, o + 116);
        e.size = rd64(dir, o + 120);
        if (nameLen >= 2 && nameLen <= 64) {
            const QByteArray raw = dir.mid(o, nameLen - 2);
            e.name = QString::fromUtf16(reinterpret_cast<const char16_t*>(raw.constData()),
                                        (nameLen - 2) / 2);
        }
        // Altium prefixes directory names with a control byte (0x01/0x02/0x05)
        // in some writers; the name people see is the rest.
        while (!e.name.isEmpty() && e.name.at(0).unicode() < 0x20)
            e.name.remove(0, 1);
        entries.append(e);
    }

    const DirEntry* root = nullptr;
    for (const DirEntry& e : entries)
        if (e.type == 5) {
            root = &e;
            break;
        }
    if (!root) {
        error = QStringLiteral("OLE document has no root entry");
        return false;
    }
    if (root->start < 0xFFFFFFFA)
        for (const quint32 s : chain(root->start))
            m_miniStream += sector(s);

    if (miniFatStart < 0xFFFFFFFA) {
        QByteArray mf;
        for (const quint32 s : chain(miniFatStart))
            mf += sector(s);
        m_miniFat.reserve(mf.size() / 4);
        for (int o = 0; o + 4 <= mf.size(); o += 4)
            m_miniFat.append(rd32(mf, o));
    }

    for (const DirEntry& e : entries) {
        if (e.type != 2 || e.name.isEmpty())
            continue;
        m_streams.insert(e.name, readStream(e));
    }
    return true;
}

QByteArray Cfb::readStream(const DirEntry& e) const
{
    QByteArray out;
    if (e.size < m_cutoff) {
        quint32 cur = e.start;
        int guard = 0;
        while (cur < 0xFFFFFFFA && guard++ < (1 << 22)) {
            out += m_miniStream.mid(int(cur) * m_miniSize, m_miniSize);
            if (int(cur) >= m_miniFat.size())
                break;
            cur = m_miniFat[int(cur)];
        }
    } else {
        for (const quint32 s : chain(e.start))
            out += sector(s);
    }
    if (e.size < quint64(out.size()))
        out.truncate(int(e.size));
    return out;
}

// --------------------------------------------------------------- records

struct Rec {
    QHash<QString, QString> p;

    bool has(const QString& k) const { return p.contains(k); }
    QString s(const QString& k) const { return p.value(k); }
    QString type() const { return p.value(QStringLiteral("RECORD")); }
    int i(const QString& k, int def = 0) const
    {
        bool ok = false;
        const double v = p.value(k).toDouble(&ok);
        return ok ? int(v) : def;
    }
    // Numeric value + its optional _FRAC companion, in raw units.
    double u(const QString& k) const
    {
        bool ok = false;
        const double v = p.value(k).toDouble(&ok);
        double frac = 0.0;
        if (p.contains(k + QStringLiteral("_FRAC"))) {
            bool ok2 = false;
            frac = p.value(k + QStringLiteral("_FRAC")).toDouble(&ok2);
            if (!ok2)
                frac = 0.0;
        }
        return (ok ? v : 0.0) + frac / 100000.0;
    }
};

bool recordPayloadLooksValid(const QByteArray& payload)
{
    if (payload.isEmpty())
        return false;
    return payload.at(0) == '|' || payload.startsWith("HEADER=");
}

// Walks a stream whose records start at `off` with a `lenBytes`-wide payload
// length. Returns false when the framing does not reach the end of the stream.
bool walkRecords(const QByteArray& data, int lenBytes, QVector<QByteArray>& out)
{
    out.clear();
    int off = 0;
    while (off + 4 <= data.size()) {
        const int len = lenBytes == 2 ? int(rd16(data, off)) : int(rd32(data, off));
        if (len <= 0 || off + 4 + len > data.size()) {
            if (len == 0 && off + 4 == data.size())
                break; // a clean end
            return false;
        }
        const QByteArray payload = data.mid(off + 4, len);
        if (!recordPayloadLooksValid(payload))
            return false;
        out.append(payload);
        off += 4 + len;
    }
    return off == data.size() && !out.isEmpty();
}

bool parseRecords(const QByteArray& data, QVector<Rec>& out, QString& error)
{
    QVector<QByteArray> payloads;
    if (!walkRecords(data, 4, payloads) && !walkRecords(data, 2, payloads)) {
        error = QStringLiteral("unrecognised record framing (%1 bytes, first 8: %2)")
                    .arg(data.size())
                    .arg(QString::fromLatin1(data.left(8).toHex()));
        return false;
    }
    out.clear();
    out.reserve(payloads.size());
    for (const QByteArray& payload : payloads) {
        Rec r;
        const QString text = cp1252(payload);
        const QStringList toks = text.split(QLatin1Char('|'), Qt::SkipEmptyParts);
        for (const QString& tok : toks) {
            const int eq = tok.indexOf(QLatin1Char('='));
            if (eq <= 0)
                continue;
            const QString key = tok.left(eq).trimmed();
            if (!key.isEmpty())
                r.p.insert(key, tok.mid(eq + 1));
        }
        out.append(std::move(r));
    }
    return true;
}

// ------------------------------------------------------------- geometry

Vec2d point(const Rec& r, const QString& xk = QStringLiteral("LOCATION.X"),
            const QString& yk = QStringLiteral("LOCATION.Y"))
{
    return Vec2d{r.u(xk) * kUnitMm, r.u(yk) * kUnitMm};
}

double lenMm(const Rec& r, const QString& k)
{
    return r.u(k) * kUnitMm;
}

ColorSpec colorOf(const Rec& r, const QString& k = QStringLiteral("COLOR"))
{
    if (!r.has(k))
        return ColorSpec{};
    // Delphi TColor: 0x00BBGGRR.
    const quint32 c = quint32(r.i(k));
    ColorSpec spec;
    spec.byLayer = false;
    spec.rgb = ((c & 0xFFu) << 16) | (c & 0xFF00u) | ((c >> 16) & 0xFFu);
    return spec;
}

// LINEWIDTH is an enumeration, not a width.
double lineWidthMm(int lw)
{
    switch (lw) {
    case 1: return 0.254;  // 10 mil
    case 2: return 0.508;  // 20 mil
    case 3: return 1.016;  // 40 mil
    default: return 0.1016; // omitted = 4 mil
    }
}

double rotRad(int orientation)
{
    return (orientation & 3) * (M_PI / 2.0);
}

enum LayerSlot { LSheet = 0, LParts, LWire, LPorts, LLabels, LSlotCount };

struct LayerSpec {
    const char* name;
    quint32 rgb;
    int rank;
};

const LayerSpec kLayers[LSlotCount] = {
    {"Feuille", 0xB0B0B0, 2},
    {"Composants", 0x800000, 10},
    {"Fils", 0x000080, 20},
    {"Ports", 0x008000, 30},
    {"Etiquettes", 0x008080, 40},
};

// ---------------------------------------------------------------- builder

class Builder {
public:
    explicit Builder(SchDocImportResult& res)
    {
        res.document = std::make_unique<Document>();
        m_doc = res.document.get();
        m_res = &res;
        for (int i = 0; i < 8; ++i)
            m_fontSize[i] = 10.0;
    }

    void run(const QVector<Rec>& recs);

private:
    Document* m_doc = nullptr;
    SchDocImportResult* m_res = nullptr;
    LayerId m_layer[LSlotCount] = {};
    double m_fontSize[8] = {};
    double m_pageW = 0.0, m_pageH = 0.0;
    int m_unknownRecords = 0;

    double textEm(const Rec& r, const QString& idKey = QStringLiteral("FONTID")) const
    {
        int id = r.i(idKey, 0);
        if (id <= 0 || id >= 8)
            id = m_sysFont > 0 ? m_sysFont : 1;
        return m_fontSize[id] * kUnitMm * kEmRatio;
    }
    int m_sysFont = 1;

    void warn(const QString& w) { m_res->warnings.append(w); }
    void skip(const Rec& r, const char* kind);

    // Component identity, lifted from the record tree (OWNERINDEX): the
    // component record (RECORD=1) owns its pins (RECORD=2), its designator
    // (RECORD=34) and its parameters (RECORD=41, NAME=Value/Footprint/...).
    // Nothing is drawn for a component: the attributes ride on its children's
    // `extra()` bag, so the entity count of S1 does not move.
    struct CompInfo {
        QString designator;
        QString libref;
        QString value;
        QString footprint;
        QString comment;
    };
    void buildComponentTable(const QVector<Rec>& recs);
    const CompInfo* compFor(int ownerIndex) const
    {
        if (ownerIndex <= 0)
            return nullptr;
        const auto it = m_comp.constFind(ownerIndex + m_ownerOffset);
        return it == m_comp.constEnd() ? nullptr : &it.value();
    }
    void tagComponent(Entity* e, const CompInfo& ci) const
    {
        e->setExtraValue(QStringLiteral("sch.comp"), ci.designator);
        e->setExtraValue(QStringLiteral("sch.compref"), ci.libref);
        e->setExtraValue(QStringLiteral("sch.compvalue"),
                         ci.value.isEmpty() ? ci.comment : ci.value);
        e->setExtraValue(QStringLiteral("sch.compfp"), ci.footprint);
    }
    QHash<int, CompInfo> m_comp; // key: 1-based record ordinal
    int m_ownerOffset = 1;       // ordinal = OWNERINDEX + this

    // `role` lands in the entity's open JSON bag as "sch.role": the geometry
    // stays plain 2D, but the electrical meaning rides along (a net builder or
    // the inspector can tell a wire from a symbol stroke without guessing).
    EntityId add(std::unique_ptr<Entity> e, int slot, const char* role = nullptr)
    {
        e->setLayerId(m_layer[slot]);
        if (role)
            e->setExtraValue(QStringLiteral("sch.role"), QString::fromLatin1(role));
        m_res->entities++;
        return m_doc->addEntity(std::move(e));
    }

    // Records the point a label/port hangs off: that anchor, not the drawn text
    // origin, is what a net builder joins.
    void tagAnchor(EntityId id, const Vec2d& p)
    {
        if (Entity* e = m_doc->entity(id)) {
            e->setExtraValue(QStringLiteral("sch.connx"), p.x);
            e->setExtraValue(QStringLiteral("sch.conny"), p.y);
        }
    }

    EntityId addText(const Vec2d& pos, double h, double rot, const QString& text, int slot,
                     const ColorSpec& color, int justification = 0,
                     const char* role = nullptr);
    void addStroke(const std::vector<Vec2d>& pts, bool closed, double width, int slot,
                   const ColorSpec& color, const char* role = nullptr);
    void addFill(const std::vector<Vec2d>& pts, const ColorSpec& areaColor, int slot);

    void sheet(const Rec& r);
    void component(const Rec& r, int index);
    void pin(const Rec& r);
    void line(const Rec& r);
    void rect(const Rec& r);
    void polygon(const Rec& r, bool closed);
    void arc(const Rec& r);
    void polyline(const Rec& r, bool closed);
    void ellipticalArc(const Rec& r);
    void roundRect(const Rec& r);
    void bezier(const Rec& r);
    void wire(const Rec& r, int slot, const char* role);
    void junction(const Rec& r);
    void powerPort(const Rec& r);
    void port(const Rec& r);
    EntityId label(const Rec& r, int slot, const char* role);
    void noErc(const Rec& r);
    void warningSign(const Rec& r);
    void textFrame(const Rec& r);
    void sheetSymbol(const Rec& r);
    void sheetEntry(const Rec& r);
    void busEntry(const Rec& r);

    static std::vector<Vec2d> vertexList(const Rec& r, int count)
    {
        std::vector<Vec2d> pts;
        pts.reserve(size_t(std::max(0, count)));
        for (int k = 1; k <= count; ++k)
            pts.push_back(Vec2d{r.u(QStringLiteral("X%1").arg(k)) * kUnitMm,
                                r.u(QStringLiteral("Y%1").arg(k)) * kUnitMm});
        return pts;
    }
};

void Builder::skip(const Rec& r, const char* kind)
{
    ++m_res->skipped;
    const QString t = QString::fromLatin1(kind);
    if (m_res->skippedTypes.size() < 24 && !m_res->skippedTypes.contains(t))
        m_res->skippedTypes.append(t);
    Q_UNUSED(r)
}

EntityId Builder::addText(const Vec2d& pos, double h, double rot, const QString& text, int slot,
                          const ColorSpec& color, int justification, const char* role)
{
    if (text.isEmpty() || h <= 0.0)
        return kInvalidEntityId;
    Vec2d p = pos;
    // vikiCAD anchors text at its lower-left corner; Altium centres or
    // right-aligns along the text. A 0.62 em advance width is the estimate the
    // block attributes already use (AttDefEntity::bounds).
    const double advance = text.size() * h * 0.62;
    if (justification == 1 || justification == 4 || justification == 7)
        p.x -= advance * 0.5;
    else if (justification == 2 || justification == 5 || justification == 8)
        p.x -= advance;
    auto t = std::make_unique<TextEntity>(p, h, rot, text);
    t->setColor(color);
    return add(std::move(t), slot, role);
}

void Builder::addStroke(const std::vector<Vec2d>& pts, bool closed, double width, int slot,
                        const ColorSpec& color, const char* role)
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
    poly->setColor(color);
    add(std::move(poly), slot, role);
}

void Builder::addFill(const std::vector<Vec2d>& pts, const ColorSpec& areaColor, int slot)
{
    if (pts.size() < 3)
        return;
    auto hatch = std::make_unique<HatchEntity>();
    hatch->rings.push_back(pts);
    hatch->pattern = QStringLiteral("SOLID");
    hatch->setColor(areaColor);
    add(std::move(hatch), slot);
}

// The Sheet record also carries the page geometry and the font table every
// text record refers to by FONTID.
void Builder::sheet(const Rec& r)
{
    m_pageW = r.u(QStringLiteral("CUSTOMX")) * kUnitMm;
    m_pageH = r.u(QStringLiteral("CUSTOMY")) * kUnitMm;
    const int fonts = r.i(QStringLiteral("FONTIDCOUNT"), 0);
    for (int i = 1; i <= 7 && i <= fonts; ++i) {
        const bool ok = r.p.contains(QStringLiteral("SIZE%1").arg(i));
        const double v = r.u(QStringLiteral("SIZE%1").arg(i));
        if (ok && v > 0.0)
            m_fontSize[i] = v;
    }
    const int sys = r.i(QStringLiteral("SYSTEMFONT"), 1);
    if (sys > 0 && sys < 8)
        m_sysFont = sys;

    if (m_pageW > 1.0 && m_pageH > 1.0) {
        addStroke({Vec2d{0, 0}, Vec2d{m_pageW, 0}, Vec2d{m_pageW, m_pageH},
                   Vec2d{0, m_pageH}},
                  true, 0.2, LSheet, ColorSpec{});
        m_res->sheetSize = QStringLiteral("%1 x %2 mm")
                               .arg(m_pageW, 0, 'f', 1)
                               .arg(m_pageH, 0, 'f', 1);
    } else {
        warn(QStringLiteral("sheet: page size missing (CUSTOMX/CUSTOMY) — no frame drawn"));
    }
}

void Builder::component(const Rec& r, int index)
{
    Q_UNUSED(r)
    Q_UNUSED(index)
    ++m_res->components;
}

void Builder::pin(const Rec& r)
{
    ++m_res->pins;
    const Vec2d loc = point(r);
    const int cong = r.i(QStringLiteral("PINCONGLOMERATE"));
    static const double dx[4] = {1, 0, -1, 0};
    static const double dy[4] = {0, 1, 0, -1};
    const int dir = cong & 3;
    const double length = lenMm(r, QStringLiteral("PINLENGTH"));
    const Vec2d tip{loc.x + dx[dir] * length, loc.y + dy[dir] * length};
    const ColorSpec color = colorOf(r, QStringLiteral("COLOR"));

    // The pin line carries its electrical end as a tag: that point is what a
    // net builder joins, and it is NOT LOCATION (proven on the real sheets).
    {
        std::vector<PolyVertex> verts{PolyVertex{loc, 0.0}, PolyVertex{tip, 0.0}};
        auto line = std::make_unique<PolylineEntity>(std::move(verts), false);
        line->setWidth(kPinLineMm);
        line->setColor(color);
        line->setExtraValue(QStringLiteral("sch.role"), QStringLiteral("pin"));
        line->setExtraValue(QStringLiteral("sch.tipx"), tip.x);
        line->setExtraValue(QStringLiteral("sch.tipy"), tip.y);
        line->setExtraValue(QStringLiteral("sch.orientation"), dir);
        line->setExtraValue(QStringLiteral("sch.pinname"), r.s(QStringLiteral("NAME")));
        line->setExtraValue(QStringLiteral("sch.pinnumber"), r.s(QStringLiteral("DESIGNATOR")));
        line->setExtraValue(QStringLiteral("sch.electrical"),
                            r.i(QStringLiteral("ELECTRICAL"), 0));
        if (const CompInfo* ci = compFor(r.i(QStringLiteral("OWNERINDEX"), -1)))
            tagComponent(line.get(), *ci);
        add(std::move(line), LParts);
    }

    // Inversion bubble: a small circle at the body end.
    if (r.i(QStringLiteral("SYMBOL_OUTEREDGE")) == 1) {
        auto bubble = std::make_unique<CircleEntity>(loc, kPinLineMm * 1.2);
        bubble->setColor(color);
        add(std::move(bubble), LParts, "pin-inversion");
    }
    // Pin number: along the line, offset perpendicular; pin name: inside the
    // body, beyond the body end. Both flags live in PINCONGLOMERATE.
    const double h = textEm(r);
    const bool showName = (cong & 0x08) != 0;
    const bool showNumber = (cong & 0x10) != 0;
    const Vec2d mid{(loc.x + tip.x) * 0.5, (loc.y + tip.y) * 0.5};
    if (showNumber) {
        const QString num = r.s(QStringLiteral("DESIGNATOR")).trimmed();
        if (!num.isEmpty()) {
            Vec2d p = mid;
            if (dir == 0 || dir == 2)
                p.y += h * 0.35;
            else
                p.x += h * 0.35;
            addText(p, h, 0.0, num, LParts, color);
        }
    }
    if (showName) {
        const QString name = r.s(QStringLiteral("NAME")).trimmed();
        if (!name.isEmpty()) {
            Vec2d p = loc;
            // Push the name past the body end, then align it towards the body.
            const double w = name.size() * h * 0.62;
            if (dir == 0)
                p.x -= w + h * 0.5;
            else if (dir == 2)
                p.x += h * 0.5;
            else if (dir == 1)
                p.y -= h * 1.2;
            else
                p.y += h * 0.4;
            addText(p, h, 0.0, name, LParts, color);
        }
    }
}

void Builder::line(const Rec& r)
{
    addStroke({point(r), point(r, QStringLiteral("CORNER.X"), QStringLiteral("CORNER.Y"))},
              false, lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LParts, colorOf(r));
}

void Builder::rect(const Rec& r)
{
    const Vec2d a = point(r);
    const Vec2d b = point(r, QStringLiteral("CORNER.X"), QStringLiteral("CORNER.Y"));
    const Vec2d lo{std::min(a.x, b.x), std::min(a.y, b.y)};
    const Vec2d hi{std::max(a.x, b.x), std::max(a.y, b.y)};
    const std::vector<Vec2d> box{lo, Vec2d{hi.x, lo.y}, hi, Vec2d{lo.x, hi.y}};
    if (r.s(QStringLiteral("ISSOLID")).compare(QLatin1String("T"), Qt::CaseInsensitive) == 0)
        addFill(box, colorOf(r, QStringLiteral("AREACOLOR")), LParts);
    addStroke(box, true, lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LParts, colorOf(r));
}

void Builder::polygon(const Rec& r, bool closed)
{
    const std::vector<Vec2d> pts = vertexList(r, r.i(QStringLiteral("LOCATIONCOUNT")));
    if (closed
        && r.s(QStringLiteral("ISSOLID")).compare(QLatin1String("T"), Qt::CaseInsensitive) == 0)
        addFill(pts, colorOf(r, QStringLiteral("AREACOLOR")), LParts);
    addStroke(pts, closed, lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LParts, colorOf(r));
}

void Builder::polyline(const Rec& r, bool closed)
{
    addStroke(vertexList(r, r.i(QStringLiteral("LOCATIONCOUNT"))), closed,
              lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LParts, colorOf(r));
}

void Builder::arc(const Rec& r)
{
    const Vec2d c = point(r);
    const double radius = lenMm(r, QStringLiteral("RADIUS"));
    const double start = r.u(QStringLiteral("STARTANGLE")) * M_PI / 180.0;
    const double end = r.u(QStringLiteral("ENDANGLE")) * M_PI / 180.0;
    double sweep = end - start;
    if (sweep <= 0.0)
        sweep += 2.0 * M_PI;
    auto a = std::make_unique<ArcEntity>(c, radius, start, sweep);
    a->setColor(colorOf(r));
    add(std::move(a), LParts);
}

void Builder::ellipticalArc(const Rec& r)
{
    // No elliptical-arc entity: sample it into a polyline (S1 approximation).
    const Vec2d c = point(r);
    const double rx = lenMm(r, QStringLiteral("RADIUS"));
    const double ry = r.has(QStringLiteral("SECONDARYRADIUS"))
                          ? lenMm(r, QStringLiteral("SECONDARYRADIUS"))
                          : rx;
    const double start = r.u(QStringLiteral("STARTANGLE")) * M_PI / 180.0;
    const double end = r.u(QStringLiteral("ENDANGLE")) * M_PI / 180.0;
    double sweep = end - start;
    if (sweep <= 0.0)
        sweep += 2.0 * M_PI;
    const int steps = 24;
    std::vector<Vec2d> pts;
    for (int i = 0; i <= steps; ++i) {
        const double t = start + sweep * double(i) / steps;
        pts.push_back(Vec2d{c.x + rx * std::cos(t), c.y + ry * std::sin(t)});
    }
    addStroke(pts, false, lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LParts, colorOf(r));
    warn(QStringLiteral("elliptical arc approximated by %1 segments (no native entity)")
             .arg(steps));
}

void Builder::roundRect(const Rec& r)
{
    const Vec2d a = point(r);
    const Vec2d b = point(r, QStringLiteral("CORNER.X"), QStringLiteral("CORNER.Y"));
    const Vec2d lo{std::min(a.x, b.x), std::min(a.y, b.y)};
    const Vec2d hi{std::max(a.x, b.x), std::max(a.y, b.y)};
    const double radius = lenMm(r, QStringLiteral("CORNERRADIUS"));
    std::vector<Vec2d> pts;
    if (radius <= 0.0) {
        pts = {lo, Vec2d{hi.x, lo.y}, hi, Vec2d{lo.x, hi.y}};
    } else {
        const double rx = std::min(radius, (hi.x - lo.x) * 0.5);
        const double ry = std::min(radius, (hi.y - lo.y) * 0.5);
        const int steps = 6;
        const Vec2d centres[4] = {{hi.x - rx, lo.y + ry},
                                  {hi.x - rx, hi.y - ry},
                                  {lo.x + rx, hi.y - ry},
                                  {lo.x + rx, lo.y + ry}};
        const double base[4] = {-M_PI / 2, 0.0, M_PI / 2, M_PI};
        for (int corner = 0; corner < 4; ++corner)
            for (int i = 0; i <= steps; ++i) {
                const double t = base[corner] + (M_PI / 2) * double(i) / steps;
                pts.push_back(Vec2d{centres[corner].x + rx * std::cos(t),
                                    centres[corner].y + ry * std::sin(t)});
            }
    }
    if (r.s(QStringLiteral("ISSOLID")).compare(QLatin1String("T"), Qt::CaseInsensitive) == 0
        && pts.size() >= 3)
        addFill(pts, colorOf(r, QStringLiteral("AREACOLOR")), LParts);
    addStroke(pts, true, lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LParts, colorOf(r));
}

void Builder::bezier(const Rec& r)
{
    // Cubic Bezier through X1..X4/Y1..Y4, sampled.
    const std::vector<Vec2d> cp = vertexList(r, 4);
    if (cp.size() < 4)
        return;
    std::vector<Vec2d> pts;
    const int steps = 24;
    for (int i = 0; i <= steps; ++i) {
        const double t = double(i) / steps, s = 1.0 - t;
        const double b0 = s * s * s, b1 = 3 * s * s * t, b2 = 3 * s * t * t, b3 = t * t * t;
        pts.push_back(Vec2d{b0 * cp[0].x + b1 * cp[1].x + b2 * cp[2].x + b3 * cp[3].x,
                            b0 * cp[0].y + b1 * cp[1].y + b2 * cp[2].y + b3 * cp[3].y});
    }
    addStroke(pts, false, lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LParts, colorOf(r));
}

void Builder::wire(const Rec& r, int slot, const char* role)
{
    addStroke(vertexList(r, r.i(QStringLiteral("LOCATIONCOUNT"))), false,
              lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), slot, colorOf(r), role);
}

void Builder::junction(const Rec& r)
{
    const Vec2d c = point(r);
    auto dot = std::make_unique<CircleEntity>(c, 0.45);
    dot->setColor(colorOf(r));
    add(std::move(dot), LWire, "junction");
}

void Builder::powerPort(const Rec& r)
{
    const Vec2d loc = point(r);
    const ColorSpec color = colorOf(r);
    const double h = textEm(r);
    const int style = r.i(QStringLiteral("STYLE"), 0);
    const int orient = r.i(QStringLiteral("ORIENTATION"), 0);
    const double bar = std::max(h * 1.2, 1.2);
    // Altium draws a distinct glyph per style; the bar/arrow family covers the
    // overwhelming majority. Orientation 0 = text to the right of the symbol.
    switch (style) {
    case 1: // arrow
        addStroke({Vec2d{loc.x - bar * 0.5, loc.y}, Vec2d{loc.x, loc.y + bar},
                   Vec2d{loc.x + bar * 0.5, loc.y}},
                  false, 0.25, LPorts, color);
        break;
    case 2: // bar
        addStroke({Vec2d{loc.x - bar * 0.5, loc.y}, Vec2d{loc.x + bar * 0.5, loc.y}}, false,
                  0.4, LPorts, color);
        break;
    default: // circle-ish: a small ring reads as a power symbol at any zoom
        {
            auto ring = std::make_unique<CircleEntity>(Vec2d{loc.x, loc.y + bar * 0.4},
                                                       bar * 0.45);
            ring->setColor(color);
            add(std::move(ring), LPorts);
        }
        break;
    }
    const QString text = r.s(QStringLiteral("TEXT"));
    if (!text.isEmpty()) {
        Vec2d p = loc;
        if (orient == 0)
            p.x += bar * 0.75;
        else if (orient == 1)
            p.y += bar * 1.1;
        else if (orient == 2)
            p.x -= text.size() * h * 0.62 + bar * 0.75;
        else
            p.y -= bar * 1.6;
        tagAnchor(addText(p, h, rotRad(orient), text, LPorts, color, 0, "powerport"), loc);
    }
}

void Builder::port(const Rec& r)
{
    const Vec2d loc = point(r);
    const ColorSpec color = colorOf(r);
    const double h = textEm(r);
    const double w = std::max(lenMm(r, QStringLiteral("WIDTH")), h * 1.5);
    const double ht = std::max(lenMm(r, QStringLiteral("HEIGHT")), h * 1.4);
    const QString name = r.s(QStringLiteral("NAME"));
    const int io = r.i(QStringLiteral("IOTYPE"), 0);
    // A chevron pointing out of the sheet for outputs, in for inputs, both for
    // bidirectional: drawn as a pentagon whose tip shows the direction.
    const double tip = std::min(w, ht) * 0.4;
    std::vector<Vec2d> shape;
    if (io == 2) { // input: notch on the left
        shape = {Vec2d{loc.x, loc.y}, Vec2d{loc.x + tip, loc.y + ht * 0.5},
                 Vec2d{loc.x, loc.y + ht}, Vec2d{loc.x + w, loc.y + ht},
                 Vec2d{loc.x + w, loc.y}};
    } else if (io == 1) { // output: point on the right
        shape = {Vec2d{loc.x, loc.y}, Vec2d{loc.x + w - tip, loc.y},
                 Vec2d{loc.x + w, loc.y + ht * 0.5}, Vec2d{loc.x + w - tip, loc.y + ht},
                 Vec2d{loc.x, loc.y + ht}};
    } else {
        shape = {Vec2d{loc.x, loc.y + ht * 0.5}, Vec2d{loc.x + tip, loc.y + ht},
                 Vec2d{loc.x + w - tip, loc.y + ht}, Vec2d{loc.x + w, loc.y + ht * 0.5},
                 Vec2d{loc.x + w - tip, loc.y}, Vec2d{loc.x + tip, loc.y}};
    }
    if (r.has(QStringLiteral("AREACOLOR")))
        addFill(shape, colorOf(r, QStringLiteral("AREACOLOR")), LPorts);
    addStroke(shape, true, 0.2, LPorts, color);
    const EntityId id =
        addText(Vec2d{loc.x + tip + 0.3, loc.y + ht * 0.2}, h, 0.0, name, LPorts,
                r.has(QStringLiteral("TEXTCOLOR")) ? colorOf(r, QStringLiteral("TEXTCOLOR"))
                                                   : color,
                0, "port");
    tagAnchor(id, loc);
    // Altium anchors a port at LOCATION on some sheets and at the far flat end
    // of the body on others (measured: 23 vs 17 on S5M0PCBA1, 4 with both).
    // Both candidates are kept; the net builder takes the one that lands on a
    // conductor.
    if (Entity* e = m_doc->entity(id)) {
        e->setExtraValue(QStringLiteral("sch.connx2"), loc.x + w);
        e->setExtraValue(QStringLiteral("sch.conny2"), loc.y);
    }
}

EntityId Builder::label(const Rec& r, int slot, const char* role)
{
    const QString text = r.s(QStringLiteral("TEXT"));
    if (text.isEmpty())
        return kInvalidEntityId;
    const Vec2d loc = point(r);
    const double h = textEm(r);
    const int orient = r.i(QStringLiteral("ORIENTATION"), 0);
    const int just = r.i(QStringLiteral("JUSTIFICATION"), 0);
    // Net labels anchor at the wire end they belong to; Altium grows them
    // upwards for horizontal orientations, so lift by one text height.
    Vec2d p = loc;
    if (orient == 0)
        p.y += h * 0.25;
    else if (orient == 1)
        p.x += h * 0.25;
    const EntityId id = addText(p, h, rotRad(orient), text, slot, colorOf(r), just, role);
    tagAnchor(id, loc);
    return id;
}

void Builder::noErc(const Rec& r)
{
    const Vec2d c = point(r);
    const ColorSpec color = colorOf(r);
    const double s = 0.5;
    addStroke({Vec2d{c.x - s, c.y - s}, Vec2d{c.x + s, c.y + s}}, false, 0.2, LPorts, color);
    addStroke({Vec2d{c.x - s, c.y + s}, Vec2d{c.x + s, c.y - s}}, false, 0.2, LPorts, color);
}

void Builder::warningSign(const Rec& r)
{
    const Vec2d c = point(r);
    auto ring = std::make_unique<CircleEntity>(c, 0.6);
    ring->setColor(colorOf(r));
    add(std::move(ring), LPorts);
}

void Builder::textFrame(const Rec& r)
{
    const Vec2d a = point(r);
    const Vec2d b = point(r, QStringLiteral("CORNER.X"), QStringLiteral("CORNER.Y"));
    const ColorSpec color = colorOf(r);
    if (r.has(QStringLiteral("AREACOLOR")))
        addFill({a, Vec2d{b.x, a.y}, b, Vec2d{a.x, b.y}},
                colorOf(r, QStringLiteral("AREACOLOR")), LLabels);
    addStroke({a, Vec2d{b.x, a.y}, b, Vec2d{a.x, b.y}}, true, 0.2, LLabels, color);
    const QString text = r.s(QStringLiteral("TEXT"));
    if (!text.isEmpty())
        addText(Vec2d{a.x + 0.5, a.y + 0.5}, textEm(r), 0.0, text, LLabels, color,
                r.i(QStringLiteral("ALIGNMENT"), 0) == 1 ? 1 : 0);
}

void Builder::sheetSymbol(const Rec& r)
{
    ++m_res->sheetSymbols;
    const Vec2d loc = point(r);
    const double w = lenMm(r, QStringLiteral("XSIZE"));
    const double hgt = lenMm(r, QStringLiteral("YSIZE"));
    const ColorSpec color = colorOf(r);
    addStroke({loc, Vec2d{loc.x + w, loc.y}, Vec2d{loc.x + w, loc.y + hgt},
               Vec2d{loc.x, loc.y + hgt}},
              true, 0.2, LSheet, color);
    const double h = textEm(r);
    const QString file = r.s(QStringLiteral("FILENAME"));
    const QString name = r.s(QStringLiteral("SHEETNAME"));
    if (!file.isEmpty())
        addText(Vec2d{loc.x + 0.5, loc.y + 0.3}, h, 0.0, file, LSheet, color);
    if (!name.isEmpty())
        addText(Vec2d{loc.x + 0.5, loc.y + hgt - h * 1.2}, h, 0.0, name, LSheet, color);
}

void Builder::sheetEntry(const Rec& r)
{
    const Vec2d loc = point(r);
    const ColorSpec color = colorOf(r);
    const double h = textEm(r);
    const double w = 2.5;
    addStroke({loc, Vec2d{loc.x + w, loc.y}, Vec2d{loc.x + w, loc.y + h * 1.4},
               Vec2d{loc.x, loc.y + h * 1.4}},
              true, 0.2, LSheet, color);
    const QString name = r.s(QStringLiteral("NAME"));
    if (!name.isEmpty())
        addText(Vec2d{loc.x + 0.3, loc.y + h * 0.3}, h, 0.0, name, LSheet, color);
}

void Builder::busEntry(const Rec& r)
{
    addStroke({point(r), point(r, QStringLiteral("CORNER.X"), QStringLiteral("CORNER.Y"))},
              false, lineWidthMm(r.i(QStringLiteral("LINEWIDTH"))), LWire, colorOf(r),
              "busentry");
}

// Record tree: a component record (RECORD=1) owns its designator (34), its
// parameters (41, NAME=Value/Footprint/Comment/...) and its pins (2) through
// OWNERINDEX. The corpus numbers records from 1 at the FileHeader header
// record; the published format description says 0-based. Decide ONCE, by
// majority vote, instead of guessing per record — two adjacent components
// would otherwise be confused.
void Builder::buildComponentTable(const QVector<Rec>& recs)
{
    // OWNERINDEX is not 1-based on the sheets this repo has: the FileHeader's
    // own header record is not counted, so the component at stream position N
    // is referenced as N-2. Rather than hard-code the shift of one corpus, the
    // offset is voted over the whole record list — the shift that lands the
    // most OWNERINDEX values on a component record is the file's convention.
    m_ownerOffset = 1;
    {
        int best = -1, bestVotes = 0;
        for (int off = 0; off <= 4; ++off) {
            int votes = 0;
            for (const Rec& r : recs) {
                const int owner = r.i(QStringLiteral("OWNERINDEX"), -1);
                if (owner <= 0)
                    continue;
                const int key = owner + off; // 1-based stream position
                if (key >= 1 && key <= recs.size()
                    && recs[key - 1].type() == QLatin1String("1"))
                    ++votes;
            }
            if (votes > bestVotes) {
                bestVotes = votes;
                best = off;
            }
        }
        if (best >= 0)
            m_ownerOffset = best;
    }

    for (int i = 0; i < recs.size(); ++i) {
        const Rec& r = recs[i];
        if (r.type() != QLatin1String("1"))
            continue;
        CompInfo ci;
        ci.libref = r.s(QStringLiteral("LIBREFERENCE"));
        for (const Rec& ch : recs) {
            const int owner = ch.i(QStringLiteral("OWNERINDEX"), -1);
            if (owner <= 0)
                continue;
            if (owner + m_ownerOffset != i + 1)
                continue;
            const QString t = ch.type();
            if (t == QLatin1String("34")) {
                if (ci.designator.isEmpty())
                    ci.designator = ch.s(QStringLiteral("TEXT")).trimmed();
            } else if (t == QLatin1String("41")) {
                const QString n = ch.s(QStringLiteral("NAME"));
                const QString v = ch.s(QStringLiteral("TEXT"));
                if (n.compare(QLatin1String("Value"), Qt::CaseInsensitive) == 0)
                    ci.value = v;
                else if (n.compare(QLatin1String("Footprint"), Qt::CaseInsensitive) == 0)
                    ci.footprint = v;
                else if (n.compare(QLatin1String("Comment"), Qt::CaseInsensitive) == 0
                         && ci.comment.isEmpty())
                    ci.comment = v;
            }
        }
        m_comp.insert(i + 1, ci);
    }

    int unnamed = 0;
    QHash<QString, int> used;
    for (auto it = m_comp.constBegin(); it != m_comp.constEnd(); ++it)
        if (it->designator.isEmpty())
            ++unnamed;
        else
            ++used[it->designator];
    for (auto it = used.constBegin(); it != used.constEnd(); ++it)
        if (it.value() > 1)
            warn(QStringLiteral("designator %1 is used by %2 component records — "
                                "their pins merge under one netlist entry")
                     .arg(it.key())
                     .arg(it.value()));
    if (unnamed > 0)
        warn(QStringLiteral("%1 component(s) carry no designator record — their pins "
                            "cannot be named in a netlist")
                 .arg(unnamed));
}

void Builder::run(const QVector<Rec>& recs)
{
    m_res->records = recs.size();
    for (int slot = 0; slot < LSlotCount; ++slot) {
        const LayerId id = m_doc->ensureLayer(QString::fromLatin1(kLayers[slot].name),
                                              kLayers[slot].rgb);
        m_doc->setLayerRank(id, kLayers[slot].rank);
        m_layer[slot] = id;
        m_res->layers.append(QString::fromLatin1(kLayers[slot].name));
    }

    m_doc->beginTransaction(QStringLiteral("Import SchDoc"));

    // Pass 1: the sheet record carries the font table, so it must be read
    // before any text is measured.
    for (const Rec& r : recs)
        if (r.type() == QLatin1String("31")) {
            sheet(r);
            break;
        }

    // Pass 2: component identity (designator / value / footprint) must be known
    // before the first pin or designator record is drawn — the record tree is
    // flat, the children can precede nothing: the table is built once.
    buildComponentTable(recs);

    for (int idx = 0; idx < recs.size(); ++idx) {
        const Rec& r = recs.at(idx);
        const QString t = r.type();
        if (t.isEmpty()) {
            continue; // RECORD=0 header, or a record without RECORD=
        }
        if (t == QLatin1String("1"))
            component(r, idx);
        else if (t == QLatin1String("2"))
            pin(r);
        else if (t == QLatin1String("4")) {
            // RECORD=4 is a plain Text object (symbol captions, notes): it draws
            // like a label but carries NO electrical meaning — only RECORD=25
            // is a net label.
            const EntityId id = label(r, LLabels, "text");
            const CompInfo* ci = compFor(r.i(QStringLiteral("OWNERINDEX"), -1));
            if (Entity* e = m_doc->entity(id); e && ci)
                tagComponent(e, *ci);
        }
        else if (t == QLatin1String("5"))
            bezier(r);
        else if (t == QLatin1String("6"))
            polyline(r, false);
        else if (t == QLatin1String("7"))
            polygon(r, true);
        else if (t == QLatin1String("8")) {
            // Ellipse: RADIUS + optional SECONDARYRADIUS, centre at LOCATION.
            const Vec2d c = point(r);
            const double rx = lenMm(r, QStringLiteral("RADIUS"));
            const double ry = r.has(QStringLiteral("SECONDARYRADIUS"))
                                  ? lenMm(r, QStringLiteral("SECONDARYRADIUS"))
                                  : rx;
            auto e = std::make_unique<EllipseEntity>(c, Vec2d{rx, 0.0},
                                                     rx > 0.0 ? ry / rx : 1.0);
            e->setColor(colorOf(r));
            add(std::move(e), LParts);
        } else if (t == QLatin1String("9") || t == QLatin1String("10"))
            roundRect(r);
        else if (t == QLatin1String("11"))
            ellipticalArc(r);
        else if (t == QLatin1String("12"))
            arc(r);
        else if (t == QLatin1String("13"))
            line(r);
        else if (t == QLatin1String("14"))
            rect(r);
        else if (t == QLatin1String("15"))
            sheetSymbol(r);
        else if (t == QLatin1String("16"))
            sheetEntry(r);
        else if (t == QLatin1String("17"))
            powerPort(r);
        else if (t == QLatin1String("18"))
            port(r);
        else if (t == QLatin1String("22"))
            noErc(r);
        else if (t == QLatin1String("25"))
            label(r, LLabels, "netlabel");
        else if (t == QLatin1String("26"))
            // A bus is drawn like a wire (same layer) but carries MEMBERS, not a
            // net: the role tag keeps the two apart for the net builder.
            wire(r, LWire, "bus");
        else if (t == QLatin1String("27"))
            wire(r, LWire, "wire");
        else if (t == QLatin1String("28"))
            textFrame(r);
        else if (t == QLatin1String("29"))
            junction(r);
        else if (t == QLatin1String("30"))
            skip(r, "image (RECORD=30, zlib payload in the Storage stream)");
        else if (t == QLatin1String("31"))
            ; // already handled in pass 1
        else if (t == QLatin1String("34") || t == QLatin1String("41")) {
            const QString text = r.s(QStringLiteral("TEXT"));
            const bool hidden =
                r.s(QStringLiteral("ISHIDDEN")).compare(QLatin1String("T"), Qt::CaseInsensitive) == 0;
            if (!hidden && !text.isEmpty()) {
                const bool isDesignator = t == QLatin1String("34");
                const EntityId id =
                    addText(point(r), textEm(r), rotRad(r.i(QStringLiteral("ORIENTATION"))),
                            text, LParts, colorOf(r), r.i(QStringLiteral("JUSTIFICATION"), 0),
                            isDesignator ? "designator" : "parameter");
                Entity* e = m_doc->entity(id);
                const CompInfo* ci = compFor(r.i(QStringLiteral("OWNERINDEX"), -1));
                if (e && ci)
                    tagComponent(e, *ci);
                if (e && !isDesignator)
                    e->setExtraValue(QStringLiteral("sch.paramname"),
                                     r.s(QStringLiteral("NAME")));
            }
        } else if (t == QLatin1String("37"))
            busEntry(r);
        else if (t == QLatin1String("43"))
            warningSign(r);
        else if (t == QLatin1String("44") || t == QLatin1String("45")
                 || t == QLatin1String("46") || t == QLatin1String("47")
                 || t == QLatin1String("48"))
            skip(r, qPrintable(QStringLiteral("implementation/parameter link (RECORD=%1)").arg(t)));
        else if (t == QLatin1String("0"))
            ;
        else {
            ++m_unknownRecords;
            skip(r, qPrintable(QStringLiteral("unknown RECORD=%1").arg(t)));
        }
    }

    m_doc->commitTransaction();
    m_doc->setCurrentLayer(m_layer[LWire]);
    // The virgin document's default layer "0" is residue once the sheet has
    // its own named layers; drop it after moving the caret off it.
    m_doc->dropEmptyLayerZero();

    if (m_unknownRecords > 0)
        warn(QStringLiteral("%1 record(s) of a type this importer does not know").arg(m_unknownRecords));
    if (m_doc->entityCount() == 0)
        warn(QStringLiteral("no drawable record found — the file may be a schematic "
                            "library or an unsupported Altium version"));
}

} // namespace

bool looksLikeSchDoc(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = f.read(8);
    if (!Cfb::looksLike(head))
        return false;
    // The extension is not enough: .SchLib is also an OLE2 document. Confirm a
    // schematic FileHeader record.
    const QByteArray all = f.readAll().prepend(head);
    Cfb cfb;
    QString error;
    if (!cfb.open(all, error))
        return false;
    const QByteArray fh = cfb.stream(QStringLiteral("FileHeader"));
    // .SchDoc says "Schematic Capture Binary File"; .SchLib says "Schematic
    // Library Editor Binary File" and keeps one stream per component. Only the
    // first is a drawing we can read.
    if (fh.contains("Schematic Library Editor"))
        return false;
    return fh.contains("Schematic Capture Binary File") || fh.contains("|HEADER=Protel");
}

SchDocImportResult importSchDoc(const QString& path)
{
    SchDocImportResult res;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        res.error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return res;
    }
    const QByteArray data = f.readAll();
    if (data.isEmpty()) {
        res.error = QStringLiteral("%1 is empty").arg(path);
        return res;
    }

    Cfb cfb;
    QString error;
    if (!cfb.open(data, error)) {
        res.error = QStringLiteral("%1: %2").arg(path, error);
        return res;
    }
    if (!cfb.contains(QStringLiteral("FileHeader"))) {
        res.error = QStringLiteral("%1: no FileHeader stream (not a schematic)").arg(path);
        return res;
    }
    const QByteArray header = cfb.stream(QStringLiteral("FileHeader"));
    if (header.contains("Schematic Library Editor")) {
        res.error = QStringLiteral("%1 is a schematic LIBRARY (.SchLib), not a "
                                   "schematic sheet — libraries are not imported yet")
                        .arg(path);
        return res;
    }

    QVector<Rec> recs;
    if (!parseRecords(header, recs, error)) {
        res.error = QStringLiteral("%1: %2").arg(path, error);
        return res;
    }
    Builder builder(res);
    builder.run(recs);
    res.ok = true;
    return res;
}

} // namespace viki
