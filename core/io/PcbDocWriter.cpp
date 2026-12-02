#include "PcbDocWriter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QVector>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/PcbDocPadStack.h"
#include "io/altium/Cfb.h"
#include "io/altium/CfbWriter.h"
#include "pcb/ClearanceMatrix.h"
#include "pcb/PadStack.h"
#include "pcb/RuleSets.h"

// The record offsets below are the ones PcbDocIo.cpp reads, mirrored field for
// field: a writer that disagreed with the reader by one byte would produce a
// board that reads back differently, and the round-trip test is what pins them.
// Units are Altium's 1/10 000 mil, the same as the reader's kUnitMm.

namespace viki {
namespace {

using altium::rd16;
using altium::rd32;

constexpr double kMilMm = 0.0254;
constexpr double kUnitMm = kMilMm * 1e-4;
constexpr int kNoNet = 0xFFFF;

// mm -> Altium internal units. The reader multiplied an int by kUnitMm, so an
// untouched object lands back on exactly the integer it came from.
qint32 units(double mm) { return qint32(std::llround(mm / kUnitMm)); }

void putU8(QByteArray& d, int o, quint8 v) { d[o] = char(v); }

void putU16(QByteArray& d, int o, quint16 v)
{
    d[o] = char(v & 0xFF);
    d[o + 1] = char((v >> 8) & 0xFF);
}

void putU32(QByteArray& d, int o, quint32 v)
{
    for (int i = 0; i < 4; ++i)
        d[o + i] = char((v >> (8 * i)) & 0xFF);
}

void putF64(QByteArray& d, int o, double v) { std::memcpy(d.data() + o, &v, 8); }

double getF64(const QByteArray& d, int o)
{
    double v = 0.0;
    std::memcpy(&v, d.constData() + o, 8);
    return v;
}

// ---------------------------------------------------------------- the context

struct Ctx {
    QHash<QString, int> netIndex; // net name -> its index in Nets6
    QStringList named;
    QString error;
    int recordsUpdated = 0;

    bool failed() const { return !error.isEmpty(); }
    void name(const QString& line)
    {
        if (!named.contains(line))
            named.append(line);
    }
    void fail(const QString& line)
    {
        if (error.isEmpty())
            error = line;
    }
};

// ------------------------------------------------------------------ records

// One stream of the container with its records framed. `framed` is false when
// the stream does not land on its own size (a framing this writer does not
// know): it is then carried unchanged and named, never re-framed by guesswork.
struct Stream {
    QString path;
    QByteArray source;
    bool framed = false;
    bool ascii = false;  // u32 length + body
    bool tagged = false; // Rules6: u16 tag + u32 length + body
    QVector<QByteArray> bodies;
    QVector<quint16> tags;
    QVector<quint8> types;
    QVector<QVector<QByteArray>> subs;
    int updated = 0;

    int count() const { return ascii ? bodies.size() : subs.size(); }

    QByteArray bytes() const
    {
        if (!framed)
            return source;
        QByteArray out;
        if (ascii) {
            for (int i = 0; i < bodies.size(); ++i) {
                const QByteArray& b = bodies.at(i);
                const int at = out.size();
                const int head = tagged ? 6 : 4;
                out.resize(at + head + b.size());
                if (tagged)
                    putU16(out, at, tags.value(i));
                putU32(out, at + (tagged ? 2 : 0), quint32(b.size()));
                std::memcpy(out.data() + at + head, b.constData(), size_t(b.size()));
            }
        } else {
            for (int i = 0; i < subs.size(); ++i) {
                out.append(char(types.value(i)));
                for (const QByteArray& s : subs.at(i)) {
                    const int at = out.size();
                    out.resize(at + 4 + s.size());
                    putU32(out, at, quint32(s.size()));
                    std::memcpy(out.data() + at + 4, s.constData(), size_t(s.size()));
                }
            }
        }
        return out;
    }
};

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

void frameAscii(Stream& s)
{
    int off = 0;
    while (off + 4 <= s.source.size()) {
        const int len = int(rd32(s.source, off));
        if (len <= 0 || len > s.source.size() - off - 4)
            return;
        s.bodies.append(s.source.mid(off + 4, len));
        off += 4 + len;
    }
    s.framed = off == s.source.size() && !s.bodies.isEmpty();
}

void frameTagged(Stream& s)
{
    int off = 0;
    while (off + 6 <= s.source.size()) {
        const int tag = int(rd16(s.source, off));
        const int len = int(rd32(s.source, off + 2));
        if (len <= 0 || len > s.source.size() - off - 6)
            return;
        s.tags.append(quint16(tag));
        s.bodies.append(s.source.mid(off + 6, len));
        off += 6 + len;
    }
    s.framed = off == s.source.size() && !s.bodies.isEmpty();
}

// A binary stream: a one-byte record type, then `nsubs` length-prefixed
// sub-records (PcbDocIo.h documents the count per stream).
void frameBinary(Stream& s, int nsubs)
{
    int off = 0;
    while (off < s.source.size()) {
        const quint8 type = quint8(s.source.at(off));
        off += 1;
        QVector<QByteArray> rec;
        for (int k = 0; k < nsubs; ++k) {
            QByteArray sub;
            if (!takeSub(s.source, off, sub))
                return;
            rec.append(sub);
        }
        s.types.append(type);
        s.subs.append(rec);
    }
    s.framed = off == s.source.size() && !s.subs.isEmpty();
}

// ------------------------------------------------------- records and objects
//
// A2 paired a record and an object by their SLOT ("one record per entity, in
// import order") and refused the moment the counts disagreed — which is exactly
// what closed PCBROUTE (records added), PCBTRACKDEL (records removed) and
// PCBGLOSS (both). Pairing by MEANING is what makes create and delete possible
// without guessing: a record and an object pair when they describe the same
// copper, whatever their slot in the file.
//
// The key is the record's own geometry on the READER's terms (PcbDocIo.cpp), as
// little-endian int32s of Altium units, so the two sides compare exactly and a
// value that went units -> mm -> units lands back on the same integer.
//
// The NET is deliberately NOT in the key: a renamed net must still pair with its
// own record — that pairing is how a rename is discovered at all (see
// `netRenames`). Nets are compared per pair, afterwards.
//
// A record the READER never drew (a sub-record too short, an arc with radius 0 —
// `addArc` returns before creating an entity) has no key: it is CARRIED, never
// deleted, because "no object" is not evidence that the user deleted something.
enum class Rec { Track, Via, Arc, Fill };

QString extraString(const Entity& e, const char* key); // defined below

void keyI32(QByteArray& k, qint32 v)
{
    const int at = k.size();
    k.resize(at + 4);
    putU32(k, at, quint32(v));
}

// An arc is a 16-segment polyline in the document (PcbDocIo.cpp addArc), so the
// key is that same polyline: the expansion is repeated here, segment for
// segment, because there is no other way to tell one drawn arc from another.
// Same formula, same inputs, same doubles -> the same units.
bool arcOutline(const QByteArray& sub, std::vector<Vec2d>& pts)
{
    pts.clear();
    const Vec2d center{rd32(sub, 13) * kUnitMm, rd32(sub, 17) * kUnitMm};
    const double radius = rd32(sub, 21) * kUnitMm;
    if (radius <= 0.0)
        return false;
    const double a0 = getF64(sub, 25) * M_PI / 180.0;
    const double a1 = getF64(sub, 33) * M_PI / 180.0;
    double sweep = a1 - a0;
    while (sweep <= 0.0)
        sweep += 2.0 * M_PI;
    constexpr int kSegments = 16;
    for (int i = 0; i <= kSegments; ++i) {
        const double a = a0 + sweep * double(i) / double(kSegments);
        pts.push_back(Vec2d{center.x + radius * std::cos(a), center.y + radius * std::sin(a)});
    }
    return true;
}

bool recordKey(Rec kind, const QByteArray& sub, QByteArray& key)
{
    key.clear();
    switch (kind) {
    case Rec::Track:
        if (sub.size() < 33)
            return false;
        keyI32(key, int(quint8(sub.at(0))));
        keyI32(key, qint32(rd32(sub, 13)));
        keyI32(key, qint32(rd32(sub, 17)));
        keyI32(key, qint32(rd32(sub, 21)));
        keyI32(key, qint32(rd32(sub, 25)));
        keyI32(key, qint32(rd32(sub, 29)));
        return true;
    case Rec::Via:
        if (sub.size() < 31)
            return false;
        keyI32(key, qint32(rd32(sub, 13)));
        keyI32(key, qint32(rd32(sub, 17)));
        keyI32(key, qint32(rd32(sub, 21)));
        keyI32(key, int(quint8(sub.at(29))));
        keyI32(key, int(quint8(sub.at(30))));
        return true;
    case Rec::Fill: {
        if (sub.size() < 29)
            return false;
        // The reader draws a fill as the rectangle between its two corners
        // (min/max on each axis), so the key is that rectangle.
        const qint32 ax = qint32(rd32(sub, 13)), ay = qint32(rd32(sub, 17));
        const qint32 bx = qint32(rd32(sub, 21)), by = qint32(rd32(sub, 25));
        keyI32(key, int(quint8(sub.at(0))));
        keyI32(key, std::min(ax, bx));
        keyI32(key, std::min(ay, by));
        keyI32(key, std::max(ax, bx));
        keyI32(key, std::max(ay, by));
        return true;
    }
    case Rec::Arc: {
        if (sub.size() < 45)
            return false;
        std::vector<Vec2d> pts;
        if (!arcOutline(sub, pts))
            return false;
        keyI32(key, int(quint8(sub.at(0))));
        keyI32(key, qint32(rd32(sub, 41)));
        for (const Vec2d& p : pts) {
            keyI32(key, units(p.x));
            keyI32(key, units(p.y));
        }
        return true;
    }
    }
    return false;
}

bool objectKey(Rec kind, const Entity& e, QByteArray& key)
{
    key.clear();
    const QJsonValue lv = e.extra().value(QStringLiteral("pcb.layer"));
    if (!lv.isDouble())
        return false;
    const int layer = lv.toInt();
    switch (kind) {
    case Rec::Track: {
        const auto* pl = dynamic_cast<const PolylineEntity*>(&e);
        if (!pl || pl->vertices().size() != 2 || pl->isClosed())
            return false;
        keyI32(key, layer);
        keyI32(key, units(pl->vertices()[0].pos.x));
        keyI32(key, units(pl->vertices()[0].pos.y));
        keyI32(key, units(pl->vertices()[1].pos.x));
        keyI32(key, units(pl->vertices()[1].pos.y));
        keyI32(key, units(pl->width()));
        return true;
    }
    case Rec::Via: {
        const auto* c = dynamic_cast<const CircleEntity*>(&e);
        if (!c)
            return false;
        const QStringList lr = extraString(e, "pcb.via_layers").split(QLatin1Char('-'));
        if (lr.size() != 2)
            return false;
        keyI32(key, units(c->center().x));
        keyI32(key, units(c->center().y));
        keyI32(key, units(2.0 * c->radius()));
        keyI32(key, lr.at(0).toInt());
        keyI32(key, lr.at(1).toInt());
        return true;
    }
    case Rec::Fill: {
        const auto* pl = dynamic_cast<const PolylineEntity*>(&e);
        if (!pl || pl->vertices().size() != 4)
            return false;
        const BBox2d box = e.bounds();
        keyI32(key, layer);
        keyI32(key, units(box.min.x));
        keyI32(key, units(box.min.y));
        keyI32(key, units(box.max.x));
        keyI32(key, units(box.max.y));
        return true;
    }
    case Rec::Arc: {
        const auto* pl = dynamic_cast<const PolylineEntity*>(&e);
        if (!pl || pl->isClosed() || pl->vertices().size() != 17)
            return false;
        keyI32(key, layer);
        keyI32(key, units(pl->width()));
        for (const PolyVertex& v : pl->vertices()) {
            keyI32(key, units(v.pos.x));
            keyI32(key, units(v.pos.y));
        }
        return true;
    }
    }
    return false;
}

// ------------------------------------------------------- Regions6, the fill
//
// A POUR'S FILL IS A RECORD PER ISLAND, and this card is where that stops being
// a gap and becomes something the writer can state.
//
// The record (read field for field by PcbDocIo.cpp `regions()`): a 22-byte head
// (layer, net — 0xFFFF for a pour, whose net comes from Polygons6 through the
// index below —, the Polygons6 INDEX at +5, the hole count at +14, the property
// length at +18), then that many bytes of ASCII properties, then `1 + holes`
// rings, each a u32 count followed by that many f64 pairs in 1/10 000 mil.
//
// Three things this writer now knows by measurement (2026-12-01, S5M0PCBA1):
//   * the property block is ASCII key=value, not opaque bytes — it carries
//     SUBPOLYINDEX / UNIONINDEX / ARCRESOLUTION / ISSHAPEBASED / CAVITYHEIGHT,
//     none of which this writer models, so it is CLONED from a record of the
//     same pour, never synthesised (a created record therefore needs a donor,
//     the stream's own rule);
//   * the pour a record belongs to is the u16 at +5, the SAME index the reader
//     uses — the file's 19 records of S5M0PCBA1 file against Polygons6 index 0
//     (top, 3 islands: 0/0/171 holes) and 1 (bottom, 11 islands: 103 holes);
//   * a hole belongs to the island that CONTAINS it (measured: all 171 of the
//     top pour's holes sit inside the third island's outer ring).
// Same units comparison the rest of this writer pairs records with: an int per
// coordinate, so units -> mm -> units lands back on the same integer.
bool sameRingUnits(const std::vector<Vec2d>& a, const std::vector<Vec2d>& b)
{
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (units(a[i].x) != units(b[i].x) || units(a[i].y) != units(b[i].y))
            return false;
    return true;
}

// The rings of a source region record, outer first then its holes.
bool regionRings(const QByteArray& sub, QVector<std::vector<Vec2d>>& rings)
{
    rings.clear();
    if (sub.size() < 22)
        return false;
    const int holes = int(rd16(sub, 14));
    const int propsLen = int(rd32(sub, 18));
    int o = 22 + propsLen;
    if (propsLen < 0 || o > sub.size())
        return false;
    for (int k = 0; k <= holes; ++k) {
        if (o + 4 > sub.size())
            return false;
        const int n = int(rd32(sub, o));
        o += 4;
        if (n < 0 || o + n * 16 > sub.size())
            return false;
        std::vector<Vec2d> pts;
        pts.reserve(size_t(n));
        for (int i = 0; i < n; ++i) {
            pts.push_back(Vec2d{getF64(sub, o) * kUnitMm, getF64(sub, o + 8) * kUnitMm});
            o += 16;
        }
        rings.push_back(std::move(pts));
    }
    return true;
}

// The record for one island: the donor's head and property block, the hole count
// restated, the rings from the document. Nothing the reader cannot invert is
// invented — the head keeps the donor's bytes at every offset this writer does
// not model, and the property block is the donor's, whole.
QByteArray regionRecord(const QByteArray& donor, const QVector<std::vector<Vec2d>>& rings)
{
    if (donor.size() < 22 || rings.empty())
        return QByteArray();
    const int propsLen = int(rd32(donor, 18));
    if (propsLen < 0 || 22 + propsLen > donor.size())
        return QByteArray();
    QByteArray sub = donor.left(22 + propsLen);
    putU16(sub, 14, quint16(rings.size() - 1));
    for (const std::vector<Vec2d>& r : rings) {
        if (r.size() < 3)
            return QByteArray();
        int at = sub.size();
        sub.resize(at + 4);
        putU32(sub, at, quint32(r.size()));
        for (const Vec2d& p : r) {
            at = sub.size();
            sub.resize(at + 16);
            putF64(sub, at, double(units(p.x)));
            putF64(sub, at + 8, double(units(p.y)));
        }
    }
    return sub;
}

double polygonMm(QString s)
{
    s = s.trimmed();
    if (s.endsWith(QLatin1String("mil"), Qt::CaseInsensitive)) {
        s.chop(3);
        return s.trimmed().toDouble() * kMilMm;
    }
    if (s.endsWith(QLatin1String("in"), Qt::CaseInsensitive)) {
        s.chop(2);
        return s.trimmed().toDouble() * 25.4;
    }
    if (s.endsWith(QLatin1String("mm"), Qt::CaseInsensitive))
        s.chop(2);
    return s.trimmed().toDouble();
}

QHash<QString, QString> asciiProps(const QByteArray& body)
{
    QHash<QString, QString> kv;
    QByteArray b = body;
    const int nul = b.indexOf('\0');
    if (nul >= 0)
        b = b.left(nul);
    for (const QByteArray& p : b.split('|')) {
        const int eq = p.indexOf('=');
        if (eq <= 0)
            continue;
        kv.insert(QString::fromLatin1(p.left(eq)).trimmed(),
                  QString::fromLatin1(p.mid(eq + 1)).trimmed());
    }
    return kv;
}

// A pour's OUTLINE out of Polygons6, in the same terms the reader takes it: a
// ring of straight segments (KINDn = 0), the file's closing vertex dropped. An
// empty ring means "this record states no outline this writer can match a fill
// against" — said by the caller, never drawn as a chord.
std::vector<Vec2d> polygonContour(const QByteArray& body)
{
    const QHash<QString, QString> kv = asciiProps(body);
    std::vector<Vec2d> ring;
    for (int i = 0;; ++i) {
        const QString kx = QStringLiteral("VX%1").arg(i);
        if (!kv.contains(kx))
            break;
        const QString ky = QStringLiteral("VY%1").arg(i);
        if (!kv.contains(ky))
            return {};
        if (kv.value(QStringLiteral("KIND%1").arg(i)).toInt() != 0)
            return {}; // an arc: not a ring of points
        ring.push_back(Vec2d{polygonMm(kv.value(kx)), polygonMm(kv.value(ky))});
    }
    if (ring.size() >= 2 && std::abs(ring.front().x - ring.back().x) <= 1e-6
        && std::abs(ring.front().y - ring.back().y) <= 1e-6)
        ring.pop_back();
    return ring.size() >= 3 ? ring : std::vector<Vec2d>();
}

// The layer a Polygons6 record states, in the reader's numbering (PcbDocIo.cpp:
// TOP = 1, BOTTOM = 32). A board can carry the SAME outline on both sides —
// measured on S5M0PCBA1, whose two GND pours are one shape poured twice — so the
// OUTLINE alone does not name a pour: the layer does.
int polygonLayer(const QByteArray& body)
{
    const QString ly = asciiProps(body).value(QStringLiteral("LAYER")).toUpper();
    if (ly == QLatin1String("TOP"))
        return 1;
    if (ly == QLatin1String("BOTTOM"))
        return 32;
    if (ly.startsWith(QLatin1String("MID")))
        return ly.mid(3).toInt() + 1;
    return 0;
}

bool ringContainsPoint(const std::vector<Vec2d>& ring, const Vec2d& p)
{
    bool inside = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++) {
        const Vec2d& a = ring.at(i);
        const Vec2d& b = ring.at(j);
        if ((a.y > p.y) == (b.y > p.y))
            continue;
        const double x = a.x + (p.y - a.y) * (b.x - a.x) / (b.y - a.y);
        if (p.x < x)
            inside = !inside;
    }
    return inside;
}

// One output slot of a stream: the source record it reuses (-1 = a record the
// document created) and the object that patches it (null = carried as it is).
struct RecordSlot {
    int src = -1;
    const Entity* obj = nullptr;
};

struct Plan {
    QVector<RecordSlot> records;
    QVector<int> entityOf; // source record -> object index, or -1
    int deleted = 0;
    int created = 0;
    int carriedBlind = 0; // records the reader never drew: carried, named
};

// Pairs `s`'s records with `objs`, in this order of confidence:
//   1. same slot, same meaning — an untouched board stays byte-identical;
//   2. same meaning, another slot — a record moved in the file order;
//   3. leftovers, in order, for the kinds whose fields are invertible
//      (track / via): an object that was edited keeps its record and is
//      rewritten in place;
//   4. what is left: records deleted, objects created.
// Step 3 is why a MOVE is still a rewrite and not a delete+create: the board it
// writes is the same either way, but the document digest (which carries the
// entity ids and the draw order) is not.
Plan planRecords(const Stream& s, const QVector<const Entity*>& objs, Rec kind, Ctx& ctx)
{
    Plan plan;
    const int nrec = s.count();
    const int nobj = int(objs.size());
    QVector<bool> usable(nrec, false);
    QVector<QByteArray> rkey(nrec);
    for (int i = 0; i < nrec; ++i) {
        if (i < s.subs.size() && !s.subs.at(i).isEmpty())
            usable[i] = recordKey(kind, s.subs.at(i).at(0), rkey[i]);
    }
    QVector<bool> ousable(nobj, false);
    QVector<QByteArray> okey(nobj);
    for (int j = 0; j < nobj; ++j)
        ousable[j] = objectKey(kind, *objs.at(j), okey[j]);

    QVector<int> entityOf(nrec, -1);
    QVector<int> recordOf(nobj, -1);
    for (int i = 0; i < nrec && i < nobj; ++i)
        if (usable[i] && ousable[i] && rkey[i] == okey[i]) {
            entityOf[i] = i;
            recordOf[i] = i;
        }
    QHash<QByteArray, QVector<int>> byKey;
    for (int j = 0; j < nobj; ++j)
        if (ousable[j] && recordOf[j] < 0)
            byKey[okey[j]].append(j);
    for (int i = 0; i < nrec; ++i) {
        if (!usable[i] || entityOf[i] >= 0)
            continue;
        auto it = byKey.find(rkey[i]);
        if (it == byKey.end() || it->isEmpty())
            continue;
        const int j = it->takeFirst();
        entityOf[i] = j;
        recordOf[j] = i;
    }

    QVector<int> freeRecords;
    QVector<int> freeObjects;
    for (int i = 0; i < nrec; ++i) {
        if (entityOf[i] >= 0)
            continue;
        if (usable[i])
            freeRecords.append(i);
        else
            plan.carriedBlind += 1; // carried with no object, never deleted
    }
    for (int j = 0; j < nobj; ++j)
        if (recordOf[j] < 0)
            freeObjects.append(j);

    const bool invertible = kind == Rec::Track || kind == Rec::Via;
    if (invertible) {
        // The leftovers are an EDIT (a record whose object changed, so their keys
        // no longer agree) or a DELETION on one side only. Pairing them blindly in
        // order is what broke `PCBGLOSS` on S5M0PCBA1: with 30 records deleted and
        // 5 objects edited, the first five records are not the five edited ones, and
        // a record of net 13 was rewritten with the geometry of an object of net 15.
        // So they are paired WITHIN ONE NET, in order: a glide keeps its net, and a
        // deletion leaves nothing to pair with.
        const auto recordNet = [&s, kind](int i) {
            const QByteArray& sub = s.subs.at(i).at(0);
            if (kind == Rec::Track && sub.size() >= 5)
                return int(rd16(sub, 3));
            if (kind == Rec::Via && sub.size() >= 5)
                return int(rd16(sub, 3));
            return int(kNoNet);
        };
        const auto objectNet = [&objs, &ctx](int j) {
            const QString name = extraString(*objs.at(j), "pcb.net");
            if (name.isEmpty())
                return int(kNoNet);
            const auto it = ctx.netIndex.constFind(name);
            return it == ctx.netIndex.constEnd() ? -2 : *it; // -2: a net the file lacks
        };
        QHash<int, QVector<int>> recordsByNet;
        for (int i : freeRecords)
            recordsByNet[recordNet(i)].append(i);
        QHash<int, QVector<int>> objectsByNet;
        for (int j : freeObjects)
            objectsByNet[objectNet(j)].append(j);
        QVector<int> stillFreeRecords;
        for (auto it = recordsByNet.constBegin(); it != recordsByNet.constEnd(); ++it) {
            QVector<int>& pool = objectsByNet[it.key()];
            int taken = 0;
            for (int i : it.value()) {
                if (taken >= pool.size()) {
                    stillFreeRecords.append(i); // the object is gone: a deletion
                    continue;
                }
                const int j = pool.at(taken++);
                entityOf[i] = j;
                recordOf[j] = i;
            }
            pool = pool.mid(taken);
        }
        freeRecords = stillFreeRecords;
        freeObjects.clear();
        for (auto it = objectsByNet.constBegin(); it != objectsByNet.constEnd(); ++it)
            freeObjects += it.value();
        std::sort(freeObjects.begin(), freeObjects.end());
    } else if (kind == Rec::Fill) {
        // A fill can be BUILT from a clone (a new record), and a deleted one takes
        // its record away. An EDITED one is refused: the reader keeps only the
        // axis-aligned rectangle, so rewriting the record from the object would
        // drop the rotation the file carries — and with a free record and a free
        // object at the same time, an edit cannot be told from a delete+create.
        if (!freeRecords.isEmpty() && !freeObjects.isEmpty()) {
            ctx.fail(QStringLiteral("%1: %2 fill record(s) and %3 fill object(s) have no partner — an "
                                    "edited fill (or a delete and an add in one gesture), and this "
                                    "writer does not rebuild a fill from the reader's rectangle "
                                    "(its rotation lives in the record only); REFUSED rather than "
                                    "writing a board with the fill moved or half-written")
                         .arg(s.path)
                         .arg(freeRecords.size())
                         .arg(freeObjects.size()));
            return plan;
        }
    } else { // Arc: never built from the reader's outline
        if (!freeObjects.isEmpty()) {
            ctx.fail(QStringLiteral("%1: the document holds %2 arc(s) the file has no record for (an "
                                    "added or edited arc), and this writer does not build an arc "
                                    "record from the reader's 16-segment outline; REFUSED rather "
                                    "than writing a board with the arc missing")
                         .arg(s.path)
                         .arg(freeObjects.size()));
            return plan;
        }
    }

    plan.entityOf = entityOf;
    plan.deleted = int(freeRecords.size());
    plan.created = int(freeObjects.size());
    for (int i = 0; i < nrec; ++i) {
        if (entityOf[i] >= 0) {
            plan.records.append(RecordSlot{i, objs.at(entityOf[i])});
        } else if (!usable[i]) {
            plan.records.append(RecordSlot{i, nullptr}); // carried blind
        }
        // else: the object is gone from the document — the record is deleted
    }
    for (int j : freeObjects)
        plan.records.append(RecordSlot{-1, objs.at(j)});
    return plan;
}

// ------------------------------------------------------------ new records

// A brand-new record is built by CLONING a record of the same stream and
// overwriting only the fields `PcbDocIo.h` documents. Everything this writer
// cannot interpret (flags, keepout bits, the per-layer size table of a via, the
// unique ids Altium keeps elsewhere) stays a byte the BOARD wrote, instead of a
// zero this writer invented. A donor of the same layer is preferred where the
// stream has one, because the layer-dependent flags live in those bytes too.
const QByteArray& donorRecord(const Stream& s, const char* what, int layer, Ctx& ctx, int& donor)
{
    static const QByteArray empty;
    donor = -1;
    if (s.subs.isEmpty()) {
        ctx.fail(QStringLiteral("%1: the document has a new %2 but the file carries no %2 record "
                                "to build one from — the export REFUSES rather than inventing the "
                                "bytes this writer does not model")
                     .arg(s.path)
                     .arg(QString::fromLatin1(what)));
        return empty;
    }
    for (int i = 0; i < s.subs.size(); ++i) {
        if (s.subs.at(i).isEmpty() || s.subs.at(i).at(0).isEmpty())
            continue;
        if (layer >= 0 && int(quint8(s.subs.at(i).at(0).at(0))) == layer) {
            donor = i;
            return s.subs.at(i).at(0);
        }
    }
    for (int i = 0; i < s.subs.size(); ++i) {
        if (s.subs.at(i).isEmpty() || s.subs.at(i).at(0).isEmpty())
            continue;
        donor = i;
        return s.subs.at(i).at(0);
    }
    ctx.fail(QStringLiteral("%1: the document has a new %2 but no readable %2 record to build one "
                            "from — REFUSED")
                 .arg(s.path)
                 .arg(QString::fromLatin1(what)));
    return empty;
}


// "|KEY=VALUE|..." — the value of one key, or an empty array when absent.
QByteArray field(const QByteArray& body, const char* key)
{
    const QByteArray needle = QByteArray("|") + key + "=";
    int at = body.indexOf(needle);
    if (at < 0)
        return {};
    at += needle.size();
    int end = at;
    while (end < body.size() && body.at(end) != '|' && body.at(end) != '\0')
        ++end;
    return body.mid(at, end - at);
}

bool hasField(const QByteArray& body, const char* key)
{
    return body.contains(QByteArray("|") + key + "=");
}

// Rewrites one VALUE in place, keeping the record's byte order and everything
// else exactly as the file wrote it. Returns true when the bytes moved.
bool setField(QByteArray& body, const char* key, const QByteArray& value)
{
    const QByteArray needle = QByteArray("|") + key + "=";
    const int at = body.indexOf(needle);
    if (at < 0)
        return false;
    const int start = at + needle.size();
    int end = start;
    while (end < body.size() && body.at(end) != '|' && body.at(end) != '\0')
        ++end;
    if (body.mid(start, end - start) == value)
        return false;
    body.replace(start, end - start, value);
    return true;
}

// --------------------------------------------------------------- binary edits

bool patchPoint(QByteArray& sub, int at, const Vec2d& p)
{
    if (at + 8 > sub.size())
        return false;
    bool changed = false;
    const qint32 x = units(p.x);
    const qint32 y = units(p.y);
    if (qint32(rd32(sub, at)) != x) {
        putU32(sub, at, quint32(x));
        changed = true;
    }
    if (qint32(rd32(sub, at + 4)) != y) {
        putU32(sub, at + 4, quint32(y));
        changed = true;
    }
    return changed;
}

bool patchI32(QByteArray& sub, int at, qint32 v)
{
    if (at + 4 > sub.size() || qint32(rd32(sub, at)) == v)
        return false;
    putU32(sub, at, quint32(v));
    return true;
}

bool patchF64(QByteArray& sub, int at, double v)
{
    if (at + 8 > sub.size())
        return false;
    const double old = getF64(sub, at);
    if (std::abs(old - v) <= 1e-9 * std::max(1.0, std::abs(v)))
        return false;
    putF64(sub, at, v);
    return true;
}

Vec2d outlineCentre(const std::vector<PolyVertex>& verts)
{
    if (verts.empty())
        return {};
    double x0 = verts.front().pos.x, x1 = x0, y0 = verts.front().pos.y, y1 = y0;
    for (const PolyVertex& v : verts) {
        x0 = std::min(x0, v.pos.x);
        x1 = std::max(x1, v.pos.x);
        y0 = std::min(y0, v.pos.y);
        y1 = std::max(y1, v.pos.y);
    }
    return Vec2d{(x0 + x1) / 2.0, (y0 + y1) / 2.0};
}

QString extraString(const Entity& e, const char* key)
{
    return e.extra().value(QString::fromLatin1(key)).toString();
}

// The net a copper object belongs to, as the Nets6 index the file speaks;
// kNoNet for "no net", or -1 when the document names a net the file does not
// have (a refusal: writing 0xFFFF there would silently disconnect it).
int netIndexOf(const Entity& e, const Ctx& ctx, bool* unknown)
{
    const QString net = extraString(e, "pcb.net");
    *unknown = false;
    if (net.isEmpty())
        return kNoNet;
    const auto it = ctx.netIndex.constFind(net);
    if (it == ctx.netIndex.constEnd()) {
        *unknown = true;
        return -1;
    }
    return *it;
}

// ------------------------------------------------------------------ patches

// Returns true when the record's bytes moved. `required` is set for a record the
// document CREATED: there is no source byte to fall back on, so an object this
// function cannot write is a refusal, not a note.
bool patchTrack(QByteArray& sub, const QString& path, int i, const Entity& e, Ctx& ctx,
                bool required = false)
{
    const auto* pl = dynamic_cast<const PolylineEntity*>(&e);
    if (!pl || pl->vertices().size() != 2 || sub.size() < 33) {
        const QString line = QStringLiteral("%1: object %2 is not a 2-point track in the document — "
                                            "carried unchanged, its edit is NOT carried")
                                 .arg(path)
                                 .arg(i);
        if (required)
            ctx.fail(line);
        else
            ctx.name(line);
        return false;
    }
    bool changed = false;
    const QJsonValue lv = e.extra().value(QStringLiteral("pcb.layer"));
    if (lv.isDouble()) {
        const int layer = lv.toInt();
        if (layer >= 1 && layer <= 32 && int(quint8(sub.at(0))) != layer) {
            putU8(sub, 0, quint8(layer));
            changed = true;
        }
    }
    bool unknown = false;
    const int net = netIndexOf(e, ctx, &unknown);
    if (unknown) {
        ctx.fail(QStringLiteral("%1 record %2: the document puts this track on net '%3', "
                                "which Nets6 does not list — the export REFUSES rather than "
                                "writing it as \"no net\"")
                     .arg(path)
                     .arg(i)
                     .arg(extraString(e, "pcb.net")));
        return false;
    }
    if (int(rd16(sub, 3)) != net) {
        putU16(sub, 3, quint16(net));
        changed = true;
    }
    changed |= patchPoint(sub, 13, pl->vertices()[0].pos);
    changed |= patchPoint(sub, 21, pl->vertices()[1].pos);
    changed |= patchI32(sub, 29, units(pl->width()));
    return changed;
}

bool patchVia(QByteArray& sub, const QString& path, int i, const Entity& e, Ctx& ctx,
              bool required = false)
{
    const auto* c = dynamic_cast<const CircleEntity*>(&e);
    if (!c || sub.size() < 31) {
        const QString line = QStringLiteral("%1: object %2 is not a circular via in the document — "
                                            "carried unchanged, its edit is NOT carried")
                                 .arg(path)
                                 .arg(i);
        if (required)
            ctx.fail(line);
        else
            ctx.name(line);
        return false;
    }
    bool changed = false;
    bool unknown = false;
    const int net = netIndexOf(e, ctx, &unknown);
    if (unknown) {
        ctx.fail(QStringLiteral("%1 record %2: the document puts this via on net '%3', which "
                                "Nets6 does not list — REFUSED")
                     .arg(path)
                     .arg(i)
                     .arg(extraString(e, "pcb.net")));
        return false;
    }
    if (int(rd16(sub, 3)) != net) {
        putU16(sub, 3, quint16(net));
        changed = true;
    }
    changed |= patchPoint(sub, 13, c->center());
    changed |= patchI32(sub, 21, units(2.0 * c->radius()));
    // THE DRILL (card LIB-12): Vias6 sub-record 1, +25, the same 1/10 000 mil
    // unit as the diameter at +21. A record that came WITH the file already
    // states its hole and the document says the same thing, so nothing is
    // rewritten; a hole the document EDITED is carried here; and a via the
    // editor CREATED is a CLONE of a donor record, whose hole is not this via's
    // — it is overwritten with what the via states (0 = a solid barrel, which is
    // what a via with no `pcb.drill` means).
    {
        const QJsonValue stated = e.extra().value(QStringLiteral("pcb.drill"));
        const qint32 hole = stated.toDouble(0.0) > 0.0 ? units(stated.toDouble()) : 0;
        const qint32 recorded = qint32(rd32(sub, 25));
        if (required || stated.isDouble()) {
            // A via the editor CREATED is a clone: the donor's hole is not this
            // via's, so the bytes are written from what the document states (0 = a
            // solid barrel). An EXISTING via is written when it states a hole.
            if (recorded != hole) {
                putU32(sub, 25, quint32(hole));
                changed = true;
            }
        } else if (recorded > 0) {
            // The document does not know this hole (a .vkd imported before LIB-12):
            // the record's bytes are CARRIED, never erased — losing a drill is not
            // an improvement, and the line says which object it happened on.
            ctx.name(QStringLiteral("%1 record %2: the record states a %3 mm hole but the "
                                    "document states no `pcb.drill` for this via — the bytes are "
                                    "CARRIED as they are, and the export says so")
                         .arg(path)
                         .arg(i)
                         .arg(double(recorded) * kUnitMm, 0, 'f', 4));
        }
    }
    const QString layers = extraString(e, "pcb.via_layers");
    if (!layers.isEmpty()) {
        const QStringList lr = layers.split(QLatin1Char('-'));
        if (lr.size() == 2) {
            const int a = lr.at(0).toInt(), b = lr.at(1).toInt();
            if (a >= 1 && a <= 32 && int(quint8(sub.at(29))) != a) {
                putU8(sub, 29, quint8(a));
                changed = true;
            }
            if (b >= 1 && b <= 32 && int(quint8(sub.at(30))) != b) {
                putU8(sub, 30, quint8(b));
                changed = true;
            }
        }
    }
    return changed;
}

// A FILL created in the editor. The reader draws a fill as the rectangle between
// its two corners, so that rectangle is what a new record carries; the record's
// own rotation stays 0 (a rotated fill would not read back as the rectangle the
// writer claims), and the clone above keeps every byte this writer does not model.
bool writeFill(QByteArray& sub, const QString& path, int i, const Entity& e, Ctx& ctx,
               bool required)
{
    const auto* pl = dynamic_cast<const PolylineEntity*>(&e);
    if (!pl || pl->vertices().size() != 4 || sub.size() < 29) {
        const QString line = QStringLiteral("%1: object %2 is not a 4-corner fill in the document — "
                                            "its edit is NOT carried")
                                 .arg(path)
                                 .arg(i);
        if (required)
            ctx.fail(line);
        else
            ctx.name(line);
        return false;
    }
    const QJsonValue lv = e.extra().value(QStringLiteral("pcb.layer"));
    if (!lv.isDouble()) {
        ctx.fail(QStringLiteral("%1 record %2: the fill names no layer (pcb.layer) — REFUSED")
                     .arg(path)
                     .arg(i));
        return false;
    }
    bool changed = false;
    const int layer = lv.toInt();
    if (layer >= 1 && layer <= 32 && int(quint8(sub.at(0))) != layer) {
        putU8(sub, 0, quint8(layer));
        changed = true;
    }
    bool unknown = false;
    const int net = netIndexOf(e, ctx, &unknown);
    if (unknown) {
        ctx.fail(QStringLiteral("%1 record %2: the document puts this fill on net '%3', which Nets6 "
                                "does not list — REFUSED")
                     .arg(path)
                     .arg(i)
                     .arg(extraString(e, "pcb.net")));
        return false;
    }
    if (int(rd16(sub, 3)) != net) {
        putU16(sub, 3, quint16(net));
        changed = true;
    }
    const BBox2d box = e.bounds();
    changed |= patchPoint(sub, 13, box.min);
    changed |= patchPoint(sub, 21, box.max);
    if (sub.size() >= 37) {
        // the clone's rotation is the donor's; a fill this writer writes is
        // axis-aligned, which is what the reader reconstructs.
        if (std::abs(getF64(sub, 29)) > 1e-12) {
            putF64(sub, 29, 0.0);
            changed = true;
        }
    }
    return changed;
}

void patchPad(Stream& s, int i, const Entity& e, Ctx& ctx)
{
    QVector<QByteArray>& rec = s.subs[i];
    if (rec.size() < 6 || rec.at(4).size() < 49) {
        ctx.name(QStringLiteral("%1: record %2 has no readable size sub-record — carried "
                                "unchanged, its edit is NOT carried")
                     .arg(s.path)
                     .arg(i));
        return;
    }
    // A PER-LAYER TABLE (M9, pcb/PadStack.h) is a statement about this pad's
    // copper on OTHER layers, and the record that carries it (Pads6 sub-record 6)
    // rides along byte-identical — this writer never re-frames it. So the test is
    // not "does the pad have a table" but "does the RECORD already say the same
    // one": a table that arrived WITH the file is carried by that very stream,
    // and a table the document changed has no carrier here at all.
    if (rec.size() >= 6) {
        const pcb::PadStack stack = pcb::padStackOf(e);
        if (!stack.empty()) {
            const io::PadStackRead fromFile = io::readPadStackTable(rec.at(4), rec.at(5), kUnitMm);
            if (fromFile.stack.toJson() != stack.toJson()) {
                ctx.fail(QStringLiteral("%1 record %2: the document gives this pad a per-layer "
                                        "copper table (%3) that the record does not state, and this "
                                        "writer carries the Pads6 per-layer bytes unchanged — "
                                        "exporting now would ship a file that contradicts the "
                                        "board. RESET the pad (PCBPADSTACK <pad> RESET) to export, "
                                        "or keep the table in the .vkd; REFUSED")
                             .arg(s.path)
                             .arg(i)
                             .arg(stack.tokens().join(QLatin1Char(','))));
                return;
            }
        }
    }
    QByteArray& sub = rec[4];
    const auto* circle = dynamic_cast<const CircleEntity*>(&e);
    const auto* poly = dynamic_cast<const PolylineEntity*>(&e);
    if (!circle && !poly) {
        ctx.name(QStringLiteral("%1: object %2 is not a pad shape this writer knows — carried "
                                "unchanged, its edit is NOT carried")
                     .arg(s.path)
                     .arg(i));
        return;
    }
    const Vec2d centre = circle ? circle->center() : outlineCentre(poly->vertices());
    QString padName;
    if (!rec.at(0).isEmpty()) {
        const int n = std::min(int(quint8(rec.at(0).at(0))), int(rec.at(0).size()) - 1);
        padName = QString::fromLatin1(rec.at(0).mid(1, std::max(0, n)));
    }
    // A pad's SIZE is the one thing this writer refuses to guess: for a round
    // pad the circle says it, and a change there cannot come from a move.
    if (circle) {
        const qint32 d = units(2.0 * circle->radius());
        if (qint32(rd32(sub, 21)) != d || qint32(rd32(sub, 25)) != d) {
            ctx.fail(QStringLiteral("%1 record %2 (pad '%3'): its size changed in the document "
                                    "(circle diameter %4 units, the record says %5 x %6) — this "
                                    "writer carries a pad MOVE, not a pad RESIZE; REFUSED")
                         .arg(s.path)
                         .arg(i)
                         .arg(padName)
                         .arg(d)
                         .arg(qint32(rd32(sub, 21)))
                         .arg(qint32(rd32(sub, 25))));
            return;
        }
    }
    if (patchPoint(sub, 13, centre))
        s.updated += 1;
    // A pad's NET is an index into Nets6 (sub-record 5, u16 at 3 — the same
    // offset every copper record uses), and the document can MOVE it: `ECO APPLY
    // net.add:<net>` assigns a net to the pads that carried none, and `net.ren`
    // rewrites it. Carrying the old index would ship a pad wired to the wrong
    // net — measured: before this line, the export of that gesture wrote the
    // original file back and said nothing. An index the table does not have is
    // refused by name instead of becoming 0xFFFF (a disconnected pad).
    if (sub.size() >= 5) {
        bool unknown = false;
        const int net = netIndexOf(e, ctx, &unknown);
        if (unknown) {
            ctx.fail(QStringLiteral("%1 record %2 (pad '%3'): the document puts it on net '%4', "
                                    "which Nets6 does not have and this export did not create — "
                                    "writing 0xFFFF would silently disconnect it; REFUSED")
                         .arg(s.path)
                         .arg(i)
                         .arg(padName, extraString(e, "pcb.net")));
            return;
        }
        if (int(rd16(sub, 3)) != net) {
            putU16(sub, 3, quint16(net));
            s.updated += 1;
        }
    }
    // THE DRILL (card LIB-12): Pads6 sub-record 5, +45 — the four bytes between
    // `botsize` (+37) and `topshape` (+49), which the reader reads back at the
    // same offset. An imported pad already states its hole, so an untouched board
    // rewrites nothing; a hole the document EDITED is carried here; and a record
    // whose hole the document does NOT state (a .vkd imported before LIB-12) keeps
    // its bytes — CARRIED and named, never erased in silence.
    {
        const QJsonValue stated = e.extra().value(QStringLiteral("pcb.drill"));
        const qint32 hole = stated.toDouble(0.0) > 0.0 ? units(stated.toDouble()) : 0;
        const qint32 recorded = qint32(rd32(sub, 45));
        if (stated.isDouble()) {
            // The pad states a hole (or states none): the bytes follow the document.
            if (recorded != hole) {
                putU32(sub, 45, quint32(hole));
                s.updated += 1;
            }
        } else if (recorded > 0) {
            // The document does not know this hole (a .vkd imported before LIB-12):
            // the record's bytes are CARRIED, never erased, and the line says so.
            ctx.name(QStringLiteral("%1 record %2 (pad '%3'): the record states a %4 mm hole but "
                                    "the document states no `pcb.drill` — the bytes are CARRIED "
                                    "as they are, and the export says so")
                         .arg(s.path)
                         .arg(i)
                         .arg(padName)
                         .arg(double(recorded) * kUnitMm, 0, 'f', 4));
        }
    }
}

void patchText(Stream& s, int i, const Entity& e, Ctx& ctx)
{
    QVector<QByteArray>& rec = s.subs[i];
    const auto* t = dynamic_cast<const TextEntity*>(&e);
    if (!t || rec.size() < 2 || rec.at(0).size() < 40) {
        ctx.name(QStringLiteral("%1: record %2 is not a text this writer knows — carried "
                                "unchanged, its edit is NOT carried")
                     .arg(s.path)
                     .arg(i));
        return;
    }
    QByteArray& sub = rec[0];
    bool changed = false;
    changed |= patchPoint(sub, 13, t->position());
    // The reader took the absolute value of the height (a negative record height
    // is Altium's "below the anchor" flag, not a size), so compare on |h|.
    const qint32 h = units(std::abs(t->height()));
    if (std::abs(qint32(rd32(sub, 21))) != h) {
        putU32(sub, 21, quint32(h));
        changed = true;
    }
    changed |= patchF64(sub, 27, t->rotation() * 180.0 / M_PI);
    // The string lives in sub-record 2 as a legacy 8-bit run: u8 length + chars.
    const QByteArray encoded = t->text().toLatin1();
    if (t->text().toLatin1() != t->text().toUtf8()
        || encoded.size() > 255) {
        ctx.fail(QStringLiteral("%1 record %2: the document's text '%3' is not 8-bit "
                                "Latin-1 (or is longer than 255 characters), which is all this "
                                "record can hold — REFUSED")
                     .arg(s.path)
                     .arg(i)
                     .arg(t->text().left(24)));
        return;
    }
    QByteArray& str = rec[1];
    QByteArray current;
    if (!str.isEmpty())
        current = str.mid(1, std::max(0, std::min(int(quint8(str.at(0))), int(str.size()) - 1)));
    if (current != encoded) {
        QByteArray rebuilt(1 + encoded.size(), '\0');
        rebuilt[0] = char(encoded.size() & 0xFF);
        std::memcpy(rebuilt.data() + 1, encoded.constData(), size_t(encoded.size()));
        str = rebuilt;
        changed = true;
    }
    if (changed)
        s.updated += 1;
}

// Rules6: the design model is the truth for a rule, and the record is rewritten
// field by field so everything this model does not name (UNIQUEID, the
// per-layer width table, ...) survives byte-exactly.
void patchRules(Stream& s, const Document& doc, Ctx& ctx)
{
    if (s.source.isEmpty() || !s.framed) {
        ctx.name(QStringLiteral("Rules6/Data: not framed — carried unchanged, rule edits are "
                                "NOT carried"));
        return;
    }
    if (!doc.hasPcbDesign()) {
        ctx.name(QStringLiteral("Rules6/Data: the document carries no design model — the %1 "
                                "record(s) are carried unchanged")
                     .arg(s.bodies.size()));
        return;
    }
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
    const pcb::RuleSet* set = lib.byName(QString::fromLatin1(pcb::kAltiumImportSetName));
    if (!set) {
        ctx.name(QStringLiteral("Rules6/Data: the design model has no '%1' set — the %2 "
                                "record(s) are carried unchanged")
                     .arg(QString::fromLatin1(pcb::kAltiumImportSetName))
                     .arg(s.bodies.size()));
        return;
    }
    const std::vector<pcb::DesignRule>& rules = set->rules.rules;
    if (int(rules.size()) != s.bodies.size()) {
        ctx.fail(QStringLiteral("Rules6/Data: the file has %1 rule record(s) and the document's "
                                "'%2' set holds %3 — a rule was added or removed, and this writer "
                                "does not create or delete rules yet; REFUSED")
                     .arg(s.bodies.size())
                     .arg(QString::fromLatin1(pcb::kAltiumImportSetName))
                     .arg(rules.size()));
        return;
    }
    for (int i = 0; i < s.bodies.size(); ++i) {
        const pcb::DesignRule& r = rules[size_t(i)];
        QByteArray& body = s.bodies[i];
        const QByteArray kind = field(body, "RULEKIND");
        const QByteArray name = field(body, "NAME");
        if (kind != r.kind.toLatin1() || name != r.name.toLatin1()) {
            ctx.fail(QStringLiteral("Rules6/Data record %1: the file calls it '%2/%3' and the "
                                    "document calls it '%4/%5' — the two are not in the same "
                                    "order; REFUSED")
                         .arg(i)
                         .arg(QString::fromLatin1(kind), QString::fromLatin1(name), r.kind,
                              r.name));
            return;
        }
        bool changed = false;
        changed |= setField(body, "ENABLED", r.enabled ? "TRUE" : "FALSE");
        changed |= setField(body, "PRIORITY", QByteArray::number(r.priority));
        if (!r.netScope.isEmpty())
            changed |= setField(body, "NETSCOPE", r.netScope.toLatin1());
        changed |= setField(body, "SCOPE1EXPRESSION", r.scope1.toLatin1());
        changed |= setField(body, "SCOPE2EXPRESSION", r.scope2.toLatin1());
        if (hasField(body, "COMMENT"))
            changed |= setField(body, "COMMENT", r.comment.toLatin1());
        for (const pcb::RuleParam& p : r.params) {
            const QByteArray key = p.name.toLatin1();
            if (!hasField(body, key.constData())) {
                ctx.fail(QStringLiteral("Rules6/Data record %1 (rule '%2'): the document has "
                                        "parameter %3 but the record does not carry it — this "
                                        "writer does not add keys to a record; REFUSED")
                             .arg(i)
                             .arg(r.name, p.name));
                return;
            }
            changed |= setField(body, key.constData(), p.raw.toLatin1());
        }
        // A key the model dropped would be kept at its OLD value — named, never
        // silent.
        for (const QByteArray& part : body.split('|')) {
            const int eq = int(part.indexOf('='));
            if (eq <= 0)
                continue;
            const QString key = QString::fromLatin1(part.left(eq));
            if (pcb::isDesignRuleCommonKey(key))
                continue;
            if (r.param(key) == nullptr)
                ctx.name(QStringLiteral("Rules6/Data record %1 (rule '%2'): key %3 is in the "
                                        "file but not in the document's model — kept at the "
                                        "file's value")
                             .arg(i)
                             .arg(r.name, key));
        }
        if (changed)
            s.updated += 1;
    }
}

// --------------------------------------------------- Nets6: the net table
//
// A net exists in the file only if `Nets6` has a record for it: every copper
// record and every pad names its net by INDEX into that stream, and an object
// that names a net the table does not have is refused by `netIndexOf` (writing
// 0xFFFF there would silently disconnect it).
//
// That refusal used to be reachable, and MEASURED so: `ECO APPLY
// net.add:STOF_AvC` on S5M0PCBA1 puts a net on 2 pads the file never heard of,
// and the export of that board reported 107/107 streams unchanged and wrote the
// ORIGINAL FILE back — the assignment was lost in silence, because a pad's net
// index was not written either. Two halves fix it, and they are inseparable:
//
//   * here: a record is APPENDED to Nets6 for a net the document names and the
//     file lacks. Appended, never inserted, so every existing index keeps its
//     meaning and no record has to be renumbered;
//   * `patchPad`: the pad's own net index (Pads6 sub-record 5, u16 at 3) follows
//     the document instead of being carried.
//
// WHAT THE NEW RECORD IS. Not a cloned donor: that would copy the donor's
// UNIQUEID (two records, one id) and its per-net manual width table (the donor's
// widths, not this net's). It is the SKELETON the stream already uses — the keys
// EVERY net record agrees on, in the order the stream writes them, measured on
// both S5M0 boards — plus this net's NAME and a DERIVED UNIQUEID. A net with no
// `*_MRWIDTH` table is not an invention: 14 of the 32 records of S5M0PCBA1 are
// exactly that.
//
// The UNIQUEID is folded out of sha256(source digest + net name + salt), so the
// same board exported twice is the same file, and the export NAMES it as derived
// rather than passing it off as a byte the board wrote.
//
// REFUSED BY NAME: a net that only an ARC or a REGION carries — an arc is never
// patched and Regions6 is carried unchanged, so that copper would come back on
// the wrong net; a net name that is not 8-bit Latin-1 or carries `|` (it cannot
// go into a |KEY=VALUE| record); a stream that is not framed.

QString derivedNetUniqueId(const QByteArray& seed, const QString& net, const QStringList& taken)
{
    for (int salt = 0; salt < 64; ++salt) {
        QByteArray in = seed;
        in += '\n';
        in += net.toLatin1();
        in += '/';
        in += QByteArray::number(salt);
        const QByteArray h = QCryptographicHash::hash(in, QCryptographicHash::Sha256);
        QString id;
        for (int i = 0; i < 8; ++i)
            id.append(QLatin1Char(char('A' + (quint8(h.at(i)) % 26))));
        if (!taken.contains(id))
            return id;
    }
    return QString();
}

// The keys every record of the stream agrees on, as `|KEY=VALUE` in the order
// the FIRST record writes them, terminator stripped. NAME and UNIQUEID are part
// of it (their POSITION is the stream's) and the caller overwrites their values.
// `hasName` says whether the intersection even carries a NAME key — without it no
// record can be built. Empty when the stream has no record at all.
QByteArray netSkeleton(const Stream& s, bool* hasName)
{
    static const QByteArray empty;
    *hasName = false;
    if (s.bodies.isEmpty())
        return empty;
    QByteArray first = s.bodies.at(0);
    while (first.endsWith('\0'))
        first.chop(1);
    QByteArray out;
    for (const QByteArray& kv : first.split('|')) {
        const int eq = int(kv.indexOf('='));
        if (eq <= 0)
            continue;
        const QByteArray key = kv.left(eq);
        bool inAll = true;
        for (int i = 1; i < s.bodies.size() && inAll; ++i)
            inAll = hasField(s.bodies.at(i), key.constData());
        if (!inAll)
            continue;
        if (key == "NAME")
            *hasName = true;
        out += '|';
        out += kv;
    }
    return out;
}

int createNets(Stream& s, const QByteArray& seed, Ctx& ctx,
               const QVector<const Entity*>& writable, int fileNets)
{
    QStringList missing;
    for (const Entity* e : writable) {
        const QString net = extraString(*e, "pcb.net");
        if (net.isEmpty() || ctx.netIndex.contains(net) || missing.contains(net))
            continue;
        missing.append(net);
    }
    if (missing.isEmpty())
        return 0;
    if (s.source.isEmpty() || !s.framed) {
        ctx.fail(QStringLiteral("Nets6/Data: the document names net(s) '%1' that the file does not "
                                "have, and this stream is not framed — a record cannot be appended "
                                "to it; REFUSED rather than exporting a board that loses the net")
                     .arg(missing.join(QLatin1String("', '"))));
        return 0;
    }
    missing.sort();
    for (const QString& net : missing) {
        if (net.contains(QLatin1Char('|'))) {
            ctx.fail(QStringLiteral("Nets6/Data: the document's net '%1' carries '|' and cannot be "
                                    "written into a |KEY=VALUE| record; REFUSED")
                         .arg(net));
            return 0;
        }
        if (net.toLatin1() != net.toUtf8()) {
            ctx.fail(QStringLiteral("Nets6/Data: the document's net '%1' is not 8-bit Latin-1 and "
                                    "this record holds 8-bit names; REFUSED")
                         .arg(net));
            return 0;
        }
    }
    bool hasName = false;
    const QByteArray skeleton = netSkeleton(s, &hasName);
    if (skeleton.isEmpty() || !hasName) {
        ctx.fail(QStringLiteral("Nets6/Data: the stream carries no record to take the skeleton of — "
                                "a net record this writer cannot build; REFUSED"));
        return 0;
    }
    QStringList taken;
    for (const QByteArray& body : s.bodies)
        taken.append(QString::fromLatin1(field(body, "UNIQUEID")));
    int created = 0;
    for (const QString& net : missing) {
        const QString id = derivedNetUniqueId(seed, net, taken);
        if (id.isEmpty()) {
            ctx.fail(QStringLiteral("Nets6/Data: no free UNIQUEID could be derived for net '%1' — "
                                    "REFUSED rather than duplicating another record's id")
                         .arg(net));
            return 0;
        }
        QByteArray body = skeleton + '\0';
        setField(body, "NAME", net.toLatin1());
        setField(body, "UNIQUEID", id.toLatin1());
        ctx.netIndex.insert(net, fileNets + created);
        s.bodies.append(body);
        taken.append(id);
        created += 1;
    }
    return created;
}

// ------------------------------------------------------------- Classes6
//
// The MEMBERSHIP of a net class is written back. A Classes6 record is a header
// (NAME, KIND, SUPERCLASS, AUTOGENERATEDCLASS…) followed by the member list
// `M0`, `M1`, … in file order; the document's `pcb_design` model holds the same
// list (pcb/NetClass.h), and PCBCLASS ADD / REMOVE edit it inside a transaction
// (core/pcb/RuleEdit.cpp). So an "S5M0PCBA1 now holds C119" gesture is a
// document edit like any other, and this is what makes it survive the disk.
//
// WHERE THE BLOCK GOES. Measured on the 15 records of both S5M0 boards: the M
// keys are contiguous and end immediately before `|SELECTED=`, which every
// record carries. That anchor is what lets a class gain its FIRST member or lose
// its last without this writer choosing a position Altium never wrote — and a
// record with no `SELECTED` is REFUSED rather than guessed at.
//
// WHAT IS REFUSED, by name. A class ADDED or REMOVED (the counts disagree): no
// gesture creates one, and a record the file does not have has no skeleton to
// clone. A class whose NAME is not the one at its index (the two are not in the
// same order — the same refusal Rules6 makes). A member whose name is not 8-bit
// Latin-1 or carries `|` / `=`: it cannot go into a `|KEY=VALUE|` record.
//
// A record whose membership already matches the model is left BYTE-IDENTICAL,
// which is why an untouched board still exports 107/107 streams unchanged.
int memberBlockStart(const QByteArray& body, int anchor)
{
    for (int at = int(body.indexOf('|')); at >= 0 && at < anchor;
         at = int(body.indexOf('|', at + 1))) {
        if (at + 1 >= body.size() || body.at(at + 1) != 'M')
            continue;
        int d = at + 2;
        while (d < body.size() && body.at(d) >= '0' && body.at(d) <= '9')
            ++d;
        if (d > at + 2 && d < body.size() && body.at(d) == '=')
            return at;
    }
    return anchor;
}

// True when every key in [from, to) is a member key — the shape the file uses.
bool onlyMemberKeys(const QByteArray& body, int from, int to)
{
    for (int at = from; at < to;) {
        if (body.at(at) != '|')
            return false;
        int d = at + 2;
        if (d >= to || body.at(at + 1) != 'M')
            return false;
        while (d < to && body.at(d) >= '0' && body.at(d) <= '9')
            ++d;
        if (d == at + 2 || d >= to || body.at(d) != '=')
            return false;
        const int end = int(body.indexOf('|', d));
        if (end < 0 || end > to)
            return false;
        at = end;
    }
    return true;
}

int patchClasses(Stream& s, const Document& doc, Ctx& ctx)
{
    if (s.source.isEmpty() || !s.framed) {
        ctx.name(QStringLiteral("Classes6/Data: not framed — carried unchanged, a class membership "
                                "edit is NOT carried"));
        return 0;
    }
    if (!doc.hasPcbDesign()) {
        ctx.name(QStringLiteral("Classes6/Data: the document carries no design model — the %1 "
                                "record(s) are carried unchanged")
                     .arg(s.bodies.size()));
        return 0;
    }
    pcb::NetClassSet classes;
    pcb::RuleLibrary lib;
    pcb::ClearanceMatrix matrix;
    pcb::pcbDesignFromJson(doc.pcbDesign(), classes, lib, matrix);
    if (classes.size() != s.bodies.size()) {
        ctx.fail(QStringLiteral("Classes6/Data: the file has %1 class(es) and the document's model "
                                "holds %2 — a class was ADDED or REMOVED, and this writer does not "
                                "create or delete Classes6 records (a record the file does not have "
                                "has no skeleton to clone); REFUSED rather than writing a board whose "
                                "class table disagrees with the document")
                     .arg(s.bodies.size())
                     .arg(classes.size()));
        return 0;
    }
    const QByteArray selected = QByteArrayLiteral("|SELECTED=");
    int updated = 0;
    for (int i = 0; i < s.bodies.size(); ++i) {
        QByteArray& body = s.bodies[i];
        const pcb::NetClass& c = classes.classes[size_t(i)];
        const QByteArray name = field(body, "NAME");
        if (name != c.name.toLatin1()) {
            ctx.fail(QStringLiteral("Classes6/Data record %1: the file calls it '%2' and the "
                                    "document calls it '%3' — the two are not in the same order; "
                                    "REFUSED")
                         .arg(i)
                         .arg(QString::fromLatin1(name), c.name));
            return 0;
        }
        const int anchor = int(body.indexOf(selected));
        if (anchor < 0) {
            ctx.fail(QStringLiteral("Classes6/Data record %1 (class '%2'): the record carries no "
                                    "'|SELECTED=' key, so its member block has no anchor this writer "
                                    "has MEASURED — REFUSED rather than inserting the M keys at a "
                                    "position Altium never wrote")
                         .arg(i)
                         .arg(c.name));
            return 0;
        }
        QByteArray block;
        for (int k = 0; k < c.members.size(); ++k) {
            const QString& m = c.members.at(k);
            if (m.isEmpty() || m.contains(QLatin1Char('|')) || m.contains(QLatin1Char('='))) {
                ctx.fail(QStringLiteral("Classes6/Data record %1 (class '%2'): member '%3' cannot "
                                        "be written into a |KEY=VALUE| record (empty, or carries "
                                        "'|' or '='); REFUSED")
                             .arg(i)
                             .arg(c.name, m));
                return 0;
            }
            if (m.toLatin1() != m.toUtf8()) {
                ctx.fail(QStringLiteral("Classes6/Data record %1 (class '%2'): member '%3' is not "
                                        "8-bit Latin-1 and this record holds 8-bit names; REFUSED")
                             .arg(i)
                             .arg(c.name, m));
                return 0;
            }
            block += "|M" + QByteArray::number(k) + "=" + m.toLatin1();
        }
        const int start = memberBlockStart(body, anchor);
        if (!onlyMemberKeys(body, start, anchor)) {
            ctx.fail(QStringLiteral("Classes6/Data record %1 (class '%2'): the keys between the "
                                    "first M key and '|SELECTED=' are not all member keys — this "
                                    "record is not the shape this writer measured; REFUSED")
                         .arg(i)
                         .arg(c.name));
            return 0;
        }
        if (body.mid(start, anchor - start) == block)
            continue;
        body.replace(start, anchor - start, block);
        updated += 1;
    }
    return updated;
}

// ------------------------------------------------------------- components
//
// Components6 names the part's ORIGIN ("X=5657.4803mil") and its rotation
// ("ROTATION= 2.70000000000000E+002"). A moved part moves its copper, and the
// editor keeps the table's x/y with it (Document::setPcbComponents is journaled
// for exactly that reason), so the record is rewritten when - and only when -
// the document's value no longer parses equal to the text the file carries.
// Untouched parts keep the file's own digits byte for byte.
constexpr double kMilMmC = 0.0254;

// The reader's `lengthMm`: a length with an optional "mil" / "mm" suffix.
double parseLengthMm(const QString& text)
{
    QString t = text.trimmed();
    if (t.endsWith(QLatin1String("mil"), Qt::CaseInsensitive)) {
        t.chop(3);
        return t.trimmed().toDouble() * kMilMmC;
    }
    if (t.endsWith(QLatin1String("mm"), Qt::CaseInsensitive)) {
        t.chop(2);
        return t.trimmed().toDouble();
    }
    return t.toDouble() * kMilMmC; // Altium's bare number is mils
}

QByteArray milText(double mm)
{
    return QByteArray::number(mm / kMilMmC, 'f', 4) + "mil";
}

// Altium writes degrees as " 2.70000000000000E+002": a sign column (a space for
// +), fourteen decimals, and a THREE-digit exponent. Reproduced exactly, so a
// rotation this writer changes reads back as the same number in the same form.
QByteArray altiumDegrees(double deg)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "% .14E", deg);
    QByteArray out(buf);
    const int e = out.lastIndexOf('E');
    if (e < 0)
        return out;
    QByteArray exp = out.mid(e + 1);
    while (exp.size() < 4)
        exp.insert(1, '0');
    return out.left(e + 1) + exp;
}

int patchComponents(Stream& s, const Document& doc, Ctx& ctx)
{
    if (s.source.isEmpty() || !s.framed)
        return 0; // nothing to patch: named below
    if (!doc.hasPcbComponents()) {
        ctx.name(QStringLiteral("Components6/Data: %1 record(s) carried unchanged — the document "
                                "carries no component table")
                     .arg(s.count()));
        return 0;
    }
    const QJsonArray rows = doc.pcbComponents().value(QStringLiteral("components")).toArray();
    if (rows.size() != s.count()) {
        ctx.fail(QStringLiteral("Components6/Data: the file has %1 component record(s) and the "
                                "document's table holds %2 — a component was added or deleted, and "
                                "this writer does not create or delete components; REFUSED")
                     .arg(s.count())
                     .arg(rows.size()));
        return 0;
    }
    int updated = 0;
    for (int i = 0; i < s.bodies.size(); ++i) {
        QByteArray& body = s.bodies[i];
        // By SLOT, because a designator is not unique on a real board: S5M0PCBA1
        // carries TWO records named C118 (measured). The importer appends one table
        // row per record, in record order, and nothing reorders them — so the slot
        // is the identity, and the designator is the cross-check that says the two
        // sides are still the same board.
        const QJsonObject row = rows.at(i).toObject();
        const QString fileDesignator = QString::fromLatin1(field(body, "SOURCEDESIGNATOR"));
        const QString rowDesignator = row.value(QStringLiteral("designator")).toString();
        if (!rowDesignator.isEmpty() && fileDesignator != rowDesignator) {
            ctx.fail(QStringLiteral("Components6/Data record %1: the file names '%2' and the "
                                    "document's table names '%3' at that slot — the two are not "
                                    "the same board; REFUSED")
                         .arg(i)
                         .arg(fileDesignator, rowDesignator));
            return updated;
        }
        bool changed = false;
        const auto putLength = [&](const char* key, const char* rowKey) {
            if (!row.contains(QString::fromLatin1(rowKey)))
                return;
            const double mm = row.value(QString::fromLatin1(rowKey)).toDouble();
            const double old = parseLengthMm(QString::fromLatin1(field(body, key)));
            if (std::abs(old - mm) <= 1e-9)
                return;
            changed |= setField(body, key, milText(mm));
        };
        putLength("X", "x");
        putLength("Y", "y");
        if (row.contains(QStringLiteral("rotation"))) {
            const double deg = row.value(QStringLiteral("rotation")).toDouble();
            const double old = QString::fromLatin1(field(body, "ROTATION")).trimmed().toDouble();
            if (std::abs(old - deg) > 1e-6)
                changed |= setField(body, "ROTATION", altiumDegrees(deg));
        }
        if (changed)
            updated += 1;
    }
    return updated;
}

} // namespace

PcbDocWriteResult exportPcbDoc(const Document& doc, const QString& sourcePath,
                               const QString& outPath)
{
    PcbDocWriteResult res;
    res.sourcePath = sourcePath;
    res.outPath = outPath;

    // ---------------------------------------------------------- the guardrails
    {
        const QFileInfo src(sourcePath);
        const QFileInfo dst(outPath);
        if (!src.exists() || !src.isFile()) {
            res.error = QStringLiteral("%1: no such file — the export needs the .PcbDoc the "
                                       "document was imported from (EXPORTPCBDOC <out> FROM "
                                       "<board.PcbDoc>)")
                            .arg(sourcePath);
            return res;
        }
        const QString srcReal = src.canonicalFilePath();
        const QString dstReal = dst.exists() ? dst.canonicalFilePath() : dst.absoluteFilePath();
        if (!srcReal.isEmpty() && srcReal == dstReal) {
            res.error = QStringLiteral("%1 is the source file — an export never writes over the "
                                       "board it read; give another path")
                            .arg(outPath);
            return res;
        }
    }

    QFile in(sourcePath);
    if (!in.open(QIODevice::ReadOnly)) {
        res.error = QStringLiteral("cannot read %1: %2").arg(sourcePath, in.errorString());
        return res;
    }
    const QByteArray raw = in.readAll();
    in.close();
    // The source's own identity, used as the seed of anything this writer has to
    // DERIVE (a created net record's UNIQUEID): seeded from the board, so the
    // same board exported twice is the same file.
    const QByteArray sourceDigest = QCryptographicHash::hash(raw, QCryptographicHash::Sha256);

    altium::Cfb cfb;
    QString cfbError;
    if (!cfb.open(raw, cfbError)) {
        res.error = QStringLiteral("%1: %2").arg(sourcePath, cfbError);
        return res;
    }

    // The frame this writer knows: both reference boards say "PCB 6.0 Binary
    // File" in FileHeaderSix. Anything else is refused, not guessed.
    const QByteArray six = cfb.stream(QStringLiteral("FileHeaderSix"));
    if (!six.contains("PCB 6.0")) {
        res.error = QStringLiteral("%1: FileHeaderSix says '%2' — this writer covers the "
                                   "\"PCB 6.0 Binary File\" frame only (the two S5M0 boards); "
                                   "refusing to rewrite a board of another version")
                        .arg(sourcePath, QString::fromLatin1(six.left(64).trimmed()));
        return res;
    }

    Ctx ctx;

    // ------------------------------------------------------- the record model
    QHash<QString, Stream> streams;
    const auto open = [&](const char* path, bool ascii, bool tagged, int nsubs) -> Stream& {
        Stream& s = streams[QString::fromLatin1(path)];
        s.path = QString::fromLatin1(path);
        s.ascii = ascii;
        s.tagged = tagged;
        s.source = cfb.stream(s.path);
        if (!s.source.isEmpty()) {
            if (ascii) {
                if (tagged)
                    frameTagged(s);
                else
                    frameAscii(s);
            } else {
                frameBinary(s, nsubs);
            }
        }
        return s;
    };
    Stream& nets6 = open("Nets6/Data", true, false, 0);
    Stream& tracks6 = open("Tracks6/Data", false, false, 1);
    Stream& arcs6 = open("Arcs6/Data", false, false, 1);
    Stream& vias6 = open("Vias6/Data", false, false, 1);
    Stream& fills6 = open("Fills6/Data", false, false, 1);
    Stream& regions6 = open("Regions6/Data", false, false, 1);
    Stream& pads6 = open("Pads6/Data", false, false, 6);
    Stream& texts6 = open("Texts6/Data", false, false, 2);
    Stream& rules6 = open("Rules6/Data", true, true, 0);
    Stream& components6 = open("Components6/Data", true, false, 0);
    Stream& classes6 = open("Classes6/Data", true, false, 0);
    Stream& polygons6 = open("Polygons6/Data", true, false, 0);

    // Net names -> index, the numbering every copper record refers to.
    for (int i = 0; i < nets6.bodies.size(); ++i)
        ctx.netIndex.insert(QString::fromLatin1(field(nets6.bodies.at(i), "NAME")), i);

    // ------------------------------------------------- the document's objects
    QHash<QString, QVector<const Entity*>> groups;
    QVector<const Entity*> texts;
    for (const EntityId id : doc.drawOrder()) {
        const Entity* e = doc.entity(id);
        if (!e)
            continue;
        const QString role = extraString(*e, "pcb.role");
        if (role.isEmpty())
            continue;
        if (role == QLatin1String("designator") || role == QLatin1String("comment")
            || role == QLatin1String("text"))
            texts.append(e);
        else
            groups[role].append(e);
    }

    // ------------------------------------------------- records <-> objects
    const QVector<const Entity*> trackObjs = groups.value(QStringLiteral("track"));
    const QVector<const Entity*> viaObjs = groups.value(QStringLiteral("via"));
    const QVector<const Entity*> arcObjs = groups.value(QStringLiteral("arc"));
    const QVector<const Entity*> fillObjs = groups.value(QStringLiteral("fill"));
    const QVector<const Entity*> padObjs = groups.value(QStringLiteral("pad"));

    // ---------------------------------------------------- the net table (Nets6)
    // Before anything is paired: a net the document names and the file does not
    // have gets its record APPENDED, so every existing index keeps its meaning
    // and the copper below can be written against a complete table. A net only
    // an ARC or a REGION carries is refused here, because neither stream's net
    // index is rewritten.
    const int fileNets = int(nets6.bodies.size());
    QVector<const Entity*> netWritable = trackObjs;
    netWritable += viaObjs;
    netWritable += fillObjs;
    netWritable += padObjs;
    for (const Entity* e : arcObjs) {
        const QString net = extraString(*e, "pcb.net");
        if (net.isEmpty() || ctx.netIndex.contains(net))
            continue;
        ctx.fail(QStringLiteral("Arcs6/Data: the document's arc names net '%1', which Nets6 does "
                                "not have, and an arc's record is never rewritten (an arc is never "
                                "patched) — the copper would come back on the wrong net; REFUSED")
                     .arg(net));
        break;
    }
    if (!ctx.failed())
        for (const Entity* e : groups.value(QStringLiteral("region"))) {
            const QString net = extraString(*e, "pcb.net");
            if (net.isEmpty() || ctx.netIndex.contains(net))
                continue;
            ctx.fail(QStringLiteral("Regions6/Data: the document's region names net '%1', which "
                                    "Nets6 does not have, and a region that is not part of a pour "
                                    "(a DRAWING) is carried as the file states it — the copper would "
                                    "come back on the wrong net; REFUSED")
                         .arg(net));
            break;
        }
    const int netsCreated =
        ctx.failed() ? 0 : createNets(nets6, sourceDigest, ctx, netWritable, fileNets);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }

    const Plan trackPlan = planRecords(tracks6, trackObjs, Rec::Track, ctx);
    const Plan viaPlan = planRecords(vias6, viaObjs, Rec::Via, ctx);
    const Plan arcPlan = planRecords(arcs6, arcObjs, Rec::Arc, ctx);
    const Plan fillPlan = planRecords(fills6, fillObjs, Rec::Fill, ctx);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }

    // A footprint is not a route: pads and texts keep the SLOT pairing they always
    // had, and a count that disagrees is still a refusal — named, never a board
    // that quietly lost or invented a pad.
    struct StrictSlot {
        const Stream* stream;
        const char* what;
        int objects;
    };
    const QVector<StrictSlot> strict{
        {&pads6, "pad(s)", int(padObjs.size())},
        {&texts6, "text(s)", int(texts.size())},
    };
    for (const StrictSlot& slot : strict) {
        if (slot.stream->source.isEmpty() || !slot.stream->framed)
            continue; // carried unchanged, already named below
        if (slot.stream->count() != slot.objects) {
            ctx.fail(QStringLiteral("%1: the file has %2 %3 and the document holds %4 — a "
                                    "footprint or a text was added or deleted, and this writer "
                                    "creates and deletes COPPER records only (track / via / arc / "
                                    "fill); REFUSED rather than writing a board with a %3 missing "
                                    "or invented")
                         .arg(slot.stream->path)
                         .arg(slot.stream->count())
                         .arg(QString::fromLatin1(slot.what))
                         .arg(slot.objects));
        }
    }
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }

    // -------------------------------------------------------- net renames
    // A net is referred to by INDEX everywhere in the file, so a rename is not
    // "write the name somewhere": it is read off the objects that already sat on
    // that net. If every object of net 7 now names "VCC_3V3", the Nets6 record at
    // index 7 takes that name and the index keeps its meaning.
    QHash<int, QStringList> namesOfNet;
    const auto noteNet = [&namesOfNet](int net, const QString& name) {
        if (net == kNoNet || name.isEmpty())
            return;
        namesOfNet[net].append(name);
    };
    const auto observePairs = [&](const Stream& s, const Plan& plan) {
        for (const RecordSlot& sl : plan.records) {
            if (sl.src < 0 || !sl.obj)
                continue;
            const QByteArray& sub = s.subs.at(sl.src).at(0);
            if (sub.size() < 5)
                continue;
            noteNet(int(rd16(sub, 3)), extraString(*sl.obj, "pcb.net"));
        }
    };
    observePairs(tracks6, trackPlan);
    observePairs(vias6, viaPlan);
    observePairs(arcs6, arcPlan);
    observePairs(fills6, fillPlan);
    if (pads6.framed && int(padObjs.size()) == pads6.count())
        for (int i = 0; i < padObjs.size(); ++i) {
            const QVector<QByteArray>& rec = pads6.subs.at(i);
            if (rec.size() < 5 || rec.at(4).size() < 5)
                continue;
            noteNet(int(rd16(rec.at(4), 3)), extraString(*padObjs.at(i), "pcb.net"));
        }

    QHash<int, QString> renames;
    for (auto it = namesOfNet.constBegin(); it != namesOfNet.constEnd(); ++it) {
        QStringList names = it.value();
        names.removeDuplicates();
        const QByteArray fileName = field(nets6.bodies.value(it.key()), "NAME");
        if (names.isEmpty())
            continue;
        if (names.size() > 1) {
            names.sort();
            ctx.fail(QStringLiteral("Nets6/Data: the objects that sit on net %1 (file name '%2') "
                                    "name %3 different nets in the document ('%4') — which one is "
                                    "the rename is not knowable; REFUSED")
                         .arg(it.key())
                         .arg(QString::fromLatin1(fileName))
                         .arg(names.size())
                         .arg(names.join(QLatin1String("', '"))));
            continue;
        }
        if (names.first() == QString::fromLatin1(fileName))
            continue;
        const auto clash = ctx.netIndex.constFind(names.first());
        if (clash != ctx.netIndex.constEnd() && *clash != it.key()) {
            ctx.fail(QStringLiteral("Nets6/Data: net %1 is named '%2' in the file and '%3' in the "
                                    "document, but '%3' is already net %4 — renaming would merge "
                                    "two nets; REFUSED")
                         .arg(it.key())
                         .arg(QString::fromLatin1(fileName), names.first())
                         .arg(*clash));
            continue;
        }
        renames.insert(it.key(), names.first());
    }
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    // An object that STILL carries the old name would be silently renamed by
    // index; say so instead.
    for (auto it = renames.constBegin(); it != renames.constEnd(); ++it) {
        const QString old = QString::fromLatin1(field(nets6.bodies.at(it.key()), "NAME"));
        QVector<const Entity*> all = trackObjs;
        all += viaObjs;
        all += arcObjs;
        all += fillObjs;
        all += padObjs;
        for (const Entity* e : all) {
            if (extraString(*e, "pcb.net") != old)
                continue;
            ctx.fail(QStringLiteral("Nets6/Data: net %1 becomes '%2' in the document, but an object "
                                    "of the document still names '%3' — two nets would collapse "
                                    "into one index; REFUSED")
                         .arg(it.key())
                         .arg(it.value(), old));
            break;
        }
    }
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    int netsRenamed = 0;
    for (auto it = renames.constBegin(); it != renames.constEnd(); ++it) {
        if (setField(nets6.bodies[it.key()], "NAME", it.value().toLatin1())) {
            ctx.netIndex.insert(it.value(), it.key());
            netsRenamed += 1;
        }
    }

    // ---------------------------------------- the copper streams, rebuilt
    int createdRecords = 0;
    int deletedRecords = 0;
    const auto applyPlan = [&](Stream& s, const Plan& plan, Rec kind, int& updated) -> bool {
        const char* what = kind == Rec::Track ? "track" : kind == Rec::Via ? "via"
                            : kind == Rec::Fill                     ? "fill"
                                                                    : "arc";
        QVector<QVector<QByteArray>> subs;
        QVector<quint8> types;
        subs.reserve(plan.records.size());
        for (int k = 0; k < plan.records.size(); ++k) {
            const RecordSlot& sl = plan.records.at(k);
            if (sl.src >= 0) {
                subs.append(s.subs.at(sl.src));
                types.append(s.types.value(sl.src));
            } else {
                const QJsonValue lv = sl.obj->extra().value(QStringLiteral("pcb.layer"));
                const int layer = kind == Rec::Via ? -1 : (lv.isDouble() ? lv.toInt() : -1);
                int donor = -1;
                const QByteArray& base = donorRecord(s, what, layer, ctx, donor);
                if (ctx.failed())
                    return false;
                subs.append(QVector<QByteArray>{base});
                types.append(s.types.value(donor));
            }
            if (!sl.obj)
                continue;
            QByteArray& sub = subs.last()[0];
            const bool created = sl.src < 0;
            bool changed = false;
            switch (kind) {
            case Rec::Track:
                changed = patchTrack(sub, s.path, k, *sl.obj, ctx, created);
                break;
            case Rec::Via:
                changed = patchVia(sub, s.path, k, *sl.obj, ctx, created);
                break;
            case Rec::Fill:
                changed = writeFill(sub, s.path, k, *sl.obj, ctx, created);
                break;
            case Rec::Arc:
                break; // an arc is never patched: an edited one is refused above
            }
            if (ctx.failed())
                return false;
            if (created)
                createdRecords += 1;
            else if (changed)
                updated += 1;
        }
        s.subs = subs;
        s.types = types;
        return true;
    };
    int trackUpdated = 0, viaUpdated = 0, fillUpdated = 0;
    if (!applyPlan(tracks6, trackPlan, Rec::Track, trackUpdated)
        || !applyPlan(vias6, viaPlan, Rec::Via, viaUpdated)
        || !applyPlan(arcs6, arcPlan, Rec::Arc, fillUpdated)
        || !applyPlan(fills6, fillPlan, Rec::Fill, fillUpdated)) {
        res.error = ctx.error;
        return res;
    }
    tracks6.updated = trackUpdated;
    vias6.updated = viaUpdated;
    fills6.updated = fillUpdated;
    deletedRecords = trackPlan.deleted + viaPlan.deleted + arcPlan.deleted + fillPlan.deleted;

    // ------------------------------------------------- the Regions6 fill
    //
    // A pour's copper is written from the DOCUMENT whenever the document's fill is
    // no longer the file's — which since PCB-POURS-C/D is every pour a track or a
    // barrel carved. Until this block existed the export carried the file's
    // Regions6 bytes and said so, and a carve came back as copper INSIDE the pour
    // (measured: 1394 objects re-read against 1425 in the document) — a short the
    // DRC cannot see, because it measures a pour on its BOUNDARY.
    //
    // The rules, in the order they are applied:
    //   * a record whose +5 index names no Polygons6 record is a DRAWING, not a
    //     pour: carried, as before;
    //   * a pour is matched to the document's zone by its OUTLINE (the Polygons6
    //     ring against the zone's `pcb.zone.contour`), never by the zone's NAME,
    //     which is this reader's own numbering;
    //   * a pour whose fill still matches its records, in units, is CARRIED BYTE
    //     FOR BYTE — the round trip of an untouched board is unchanged by this;
    //   * a pour whose fill changed is rebuilt: each island is one record, the
    //     record it already had when it has one (so its property block stays its
    //     own), a CLONE of the pour's first record when the carve split an island
    //     into more pieces than the file had;
    //   * a pour the file states and the document no longer holds, and a zone the
    //     file has no outline for, are REFUSED by name — resurrecting a pour (or
    //     inventing one) is not an export.
    int regionCreated = 0;
    int regionDeleted = 0;
    int poursRewritten = 0;
    int poursCarried = 0;
    int poursRefused = 0;
    QStringList pourNotes;
    if (regions6.framed && !regions6.source.isEmpty()) {
        struct Piece {
            std::vector<Vec2d> outer;
            std::vector<std::vector<Vec2d>> holes;
        };
        struct ZoneFill {
            std::vector<Piece> pieces;
            std::vector<std::vector<Vec2d>> loose; // holes with no island: refused
            std::vector<Vec2d> contour;
            QString net;
            int layer = 0;
            bool bad = false; // an entity this writer cannot read as a ring
        };
        QHash<QString, ZoneFill> zones;
        QStringList zoneOrder;
        const auto zoneRing = [](const Entity* e) {
            const auto* pl = dynamic_cast<const PolylineEntity*>(e);
            std::vector<Vec2d> ring;
            if (pl)
                for (const PolyVertex& v : pl->vertices())
                    ring.push_back(v.pos);
            return ring;
        };
        for (const EntityId id : doc.drawOrder()) {
            const Entity* e = doc.entity(id);
            if (!e)
                continue;
            const QString zone = extraString(*e, "pcb.zone");
            if (zone.isEmpty())
                continue;
            const QString role = extraString(*e, "pcb.role");
            if (role != QLatin1String("region") && role != QLatin1String("region_hole")) {
                zones[zone].bad = true;
                continue;
            }
            if (!zoneOrder.contains(zone))
                zoneOrder.append(zone);
            ZoneFill& zf = zones[zone];
            std::vector<Vec2d> ring = zoneRing(e);
            if (ring.size() < 3) {
                zf.bad = true;
                continue;
            }
            if (zf.net.isEmpty())
                zf.net = extraString(*e, "pcb.net");
            if (zf.layer == 0)
                zf.layer = e->extra().value(QStringLiteral("pcb.layer")).toInt(0);
            if (role == QLatin1String("region")) {
                if (zf.contour.empty()) {
                    const QJsonValue cv =
                        e->extra().value(QStringLiteral("pcb.zone.contour"));
                    if (cv.isArray())
                        for (const QJsonValue& p : cv.toArray())
                            zf.contour.push_back(Vec2d{p.toArray().at(0).toDouble(),
                                                      p.toArray().at(1).toDouble()});
                }
                Piece piece;
                piece.outer = std::move(ring);
                zf.pieces.push_back(std::move(piece));
            } else {
                zf.loose.push_back(std::move(ring));
            }
        }
        // A hole belongs to the island that CONTAINS it (never to the one before it
        // in file order) — the same rule zoneFillIslands states for the editor.
        for (const QString& zone : zoneOrder) {
            ZoneFill& zf = zones[zone];
            std::vector<std::vector<Vec2d>> pending = std::move(zf.loose);
            zf.loose.clear();
            for (const std::vector<Vec2d>& h : pending) {
                bool placed = false;
                for (Piece& p : zf.pieces)
                    if (ringContainsPoint(p.outer, h.front())) {
                        p.holes.push_back(h);
                        placed = true;
                        break;
                    }
                if (!placed)
                    zf.loose.push_back(h);
            }
        }

        QVector<std::vector<Vec2d>> polyContours;
        QVector<int> polyLayers;
        if (polygons6.framed)
            for (const QByteArray& body : polygons6.bodies) {
                polyContours.push_back(polygonContour(body));
                polyLayers.push_back(polygonLayer(body));
            }
        QHash<int, QString> zoneOfPoly;
        for (const QString& zone : zoneOrder) {
            const ZoneFill& zf = zones.value(zone);
            if (zf.bad || zf.pieces.empty() || !zf.loose.empty()) {
                ctx.fail(QStringLiteral("Regions6/Data: pour %1 holds an entity this writer cannot read as "
                                        "a ring, or a hole no island contains — its fill would be written "
                                        "as copper somewhere else; REFUSED")
                             .arg(zone));
                poursRefused += 1;
                continue;
            }
            int found = -1;
            for (int p = 0; p < polyContours.size(); ++p) {
                if (polyContours.at(p).empty() || polyLayers.at(p) != zf.layer
                    || !sameRingUnits(polyContours.at(p), zf.contour))
                    continue;
                if (found >= 0) {
                    found = -2; // ambiguous outline: two pours on one ring
                    break;
                }
                found = p;
            }
            if (found < 0) {
                ctx.fail(QStringLiteral("Regions6/Data: pour %1 (%2, %3) has no Polygons6 record to write "
                                        "its fill into%4 — this writer rewrites the fill of a pour the file "
                                        "states, it does not create one; REFUSED")
                             .arg(zone, zf.net.isEmpty() ? QStringLiteral("no net") : zf.net)
                             .arg(zf.layer == 32 ? QStringLiteral("bottom") : QStringLiteral("top"),
                                  found == -2 ? QStringLiteral(" (two records state that outline)")
                                              : QString()));
                poursRefused += 1;
                continue;
            }
            zoneOfPoly.insert(found, zone);
        }

        // Records per pour, from the file's own index.
        QHash<int, QVector<int>> recsOfPoly;
        for (int i = 0; i < regions6.subs.size(); ++i) {
            const QByteArray& sub = regions6.subs.at(i).at(0);
            if (sub.size() < 22)
                continue; // a record the file states and this writer cannot read: carried
            const int p = int(rd16(sub, 5));
            if (p == 0xFFFF || p >= polyContours.size())
                continue; // a drawing region / region_hole, not a pour
            recsOfPoly[p].append(i);
        }
        if (!ctx.failed())
            for (auto it = recsOfPoly.constBegin(); it != recsOfPoly.constEnd(); ++it) {
                if (polyContours.at(it.key()).empty() || zoneOfPoly.contains(it.key()))
                    continue;
                ctx.fail(QStringLiteral("Regions6/Data: the file states %1 region record(s) for the pour of "
                                        "Polygons6 index %2 and the document has no fill for it — a DELETED "
                                        "pour would come back as copper; REFUSED")
                             .arg(it.value().size())
                             .arg(it.key()));
                poursRefused += 1;
                break;
            }

        QHash<int, QVector<QByteArray>> madeAt;
        QHash<int, QVector<quint8>> madeTypeAt;
        QVector<bool> skipRecord(regions6.subs.size(), false);
        if (!ctx.failed()) {
            for (int p = 0; p < polyContours.size(); ++p) {
                const QVector<int> recs = recsOfPoly.value(p);
                if (recs.isEmpty())
                    continue;
                const QString zone = zoneOfPoly.value(p);
                if (zone.isEmpty())
                    continue;
                const ZoneFill& zf = zones.value(zone);
                QVector<QVector<std::vector<Vec2d>>> fileRings(recs.size());
                for (int k = 0; k < recs.size(); ++k)
                    if (!regionRings(regions6.subs.at(recs.at(k)).at(0), fileRings[k])) {
                        ctx.fail(QStringLiteral("Regions6/Data: pour %1 states a region record this writer "
                                                "cannot read (its rings overrun it); REFUSED")
                                     .arg(zone));
                        break;
                    }
                if (ctx.failed())
                    break;

                // Pair each record with the island it draws: same outer ring first,
                // then — for an island the carve MOVED — the leftovers in order.
                QVector<int> pieceOf(recs.size(), -1);
                QVector<bool> pieceUsed(zf.pieces.size(), false);
                for (int k = 0; k < recs.size(); ++k)
                    for (int q = 0; q < int(zf.pieces.size()); ++q) {
                        if (pieceUsed.at(q) || fileRings.at(k).isEmpty())
                            continue;
                        if (!sameRingUnits(fileRings.at(k).front(), zf.pieces.at(size_t(q)).outer))
                            continue;
                        pieceOf[k] = q;
                        pieceUsed[q] = true;
                        break;
                    }
                int next = 0;
                for (int k = 0; k < recs.size(); ++k) {
                    if (pieceOf.at(k) >= 0)
                        continue;
                    while (next < int(zf.pieces.size()) && pieceUsed.at(next))
                        ++next;
                    if (next >= int(zf.pieces.size()))
                        break;
                    pieceOf[k] = next;
                    pieceUsed[next] = true;
                    ++next;
                }

                const auto ringsOf = [&zf](int q) {
                    QVector<std::vector<Vec2d>> want;
                    want.push_back(zf.pieces.at(size_t(q)).outer);
                    for (const std::vector<Vec2d>& h : zf.pieces.at(size_t(q)).holes)
                        want.push_back(h);
                    return want;
                };
                bool changed = false;
                for (int k = 0; k < recs.size(); ++k) {
                    if (pieceOf.at(k) < 0) {
                        changed = true; // this record's island is gone
                        continue;
                    }
                    const QVector<std::vector<Vec2d>> want = ringsOf(pieceOf.at(k));
                    if (want.size() != fileRings.at(k).size()) {
                        changed = true;
                        continue;
                    }
                    for (int r = 0; r < want.size(); ++r)
                        if (!sameRingUnits(want.at(r), fileRings.at(k).at(r))) {
                            changed = true;
                            break;
                        }
                }
                for (int q = 0; q < int(zf.pieces.size()); ++q)
                    if (!pieceUsed.at(q))
                        changed = true; // an island the file has no record for
                if (!changed) {
                    poursCarried += 1;
                    continue;
                }

                QVector<QByteArray> made;
                QVector<quint8> madeTypes;
                int createdHere = 0;
                for (int k = 0; k < recs.size(); ++k) {
                    if (pieceOf.at(k) < 0)
                        continue; // the island is gone: its record goes with it
                    const QByteArray rec =
                        regionRecord(regions6.subs.at(recs.at(k)).at(0), ringsOf(pieceOf.at(k)));
                    if (rec.isEmpty()) {
                        ctx.fail(QStringLiteral("Regions6/Data: pour %1 — an island has fewer than 3 "
                                                "vertices, so no record can state it; REFUSED")
                                     .arg(zone));
                        break;
                    }
                    made.append(rec);
                    madeTypes.append(regions6.types.value(recs.at(k), 11));
                }
                if (ctx.failed())
                    break;
                for (int q = 0; q < int(zf.pieces.size()); ++q) {
                    if (pieceUsed.at(q))
                        continue;
                    const QByteArray rec =
                        regionRecord(regions6.subs.at(recs.first()).at(0), ringsOf(q));
                    if (rec.isEmpty()) {
                        ctx.fail(QStringLiteral("Regions6/Data: pour %1 — an island the carve created has "
                                                "fewer than 3 vertices; REFUSED")
                                     .arg(zone));
                        break;
                    }
                    made.append(rec);
                    madeTypes.append(regions6.types.value(recs.first(), 11));
                    createdHere += 1;
                }
                if (ctx.failed())
                    break;

                regionDeleted += recs.size() - (made.size() - createdHere);
                regionCreated += createdHere;
                poursRewritten += 1;
                pourNotes << QStringLiteral("%1 (%2, %3): %4 island(s), %5 record(s) → %6")
                                 .arg(zone, zf.net.isEmpty() ? QStringLiteral("no net") : zf.net)
                                 .arg(zf.layer == 32 ? QStringLiteral("bottom")
                                                     : QStringLiteral("top"))
                                 .arg(zf.pieces.size())
                                 .arg(recs.size())
                                 .arg(made.size());
                for (int k = 1; k < recs.size(); ++k)
                    skipRecord[recs.at(k)] = true;
                madeAt.insert(recs.first(), made);
                madeTypeAt.insert(recs.first(), madeTypes);
            }
        }

        if (!ctx.failed() && (regionCreated + regionDeleted + poursRewritten) > 0) {
            QVector<QVector<QByteArray>> newSubs;
            QVector<quint8> newTypes;
            for (int i = 0; i < regions6.subs.size(); ++i) {
                if (madeAt.contains(i)) {
                    const QVector<QByteArray>& made = madeAt.value(i);
                    for (int k = 0; k < made.size(); ++k) {
                        newSubs.append(QVector<QByteArray>{made.at(k)});
                        newTypes.append(madeTypeAt.value(i).value(k, 11));
                    }
                    continue;
                }
                if (skipRecord.at(i))
                    continue;
                newSubs.append(regions6.subs.at(i));
                newTypes.append(regions6.types.value(i));
            }
            regions6.subs = newSubs;
            regions6.types = newTypes;
        }
    }

    // ------------------------------------------------------- pads and texts
    if (pads6.framed)
        for (int i = 0; i < padObjs.size(); ++i)
            patchPad(pads6, i, *padObjs.at(i), ctx);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    if (texts6.framed)
        for (int i = 0; i < texts.size(); ++i)
            patchText(texts6, i, *texts.at(i), ctx);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    patchRules(rules6, doc, ctx);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    components6.updated = patchComponents(components6, doc, ctx);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    const int classesUpdated = patchClasses(classes6, doc, ctx);
    classes6.updated = classesUpdated;
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }

    // ------------------------------------------------ the storage Headers
    // Every storage repeats its record count in `Header`. A stream whose count
    // moved states the new one, or `7z l` and the reader would disagree.
    QHash<QString, QByteArray> overrides;
    const auto fixHeader = [&](const Stream& s, const Plan& plan) {
        const int newCount = int(plan.records.size());
        const int oldCount = newCount - plan.created + plan.deleted;
        if (s.source.isEmpty() || newCount == oldCount)
            return;
        const QString header =
            s.path.section(QLatin1Char('/'), 0, 0) + QStringLiteral("/Header");
        if (!cfb.contains(header)) {
            ctx.fail(QStringLiteral("%1: the container carries no %2 to state the new record count "
                                    "(%3) — REFUSED rather than writing a stream whose count "
                                    "nothing declares")
                         .arg(s.path, header)
                         .arg(newCount));
            return;
        }
        QByteArray data(4, '\0');
        putU32(data, 0, quint32(newCount));
        overrides.insert(header, data);
    };
    fixHeader(tracks6, trackPlan);
    fixHeader(vias6, viaPlan);
    fixHeader(arcs6, arcPlan);
    fixHeader(fills6, fillPlan);
    // Regions6 has no Plan — its records are rebuilt pour by pour (the block
    // above), so its count is stated here when a carve created or took one away.
    if (!ctx.failed() && regions6.framed && (regionCreated > 0 || regionDeleted > 0)) {
        const int newCount = regions6.count();
        const int oldCount = newCount - regionCreated + regionDeleted;
        if (newCount != oldCount) {
            const QString header = QStringLiteral("Regions6/Header");
            if (!cfb.contains(header)) {
                ctx.fail(QStringLiteral("Regions6/Data: the container carries no %1 to state the new record "
                                        "count (%2) — REFUSED rather than writing a stream whose count "
                                        "nothing declares")
                             .arg(header)
                             .arg(newCount));
            } else {
                QByteArray data(4, '\0');
                putU32(data, 0, quint32(newCount));
                overrides.insert(header, data);
            }
        }
    }
    // Nets6 has no Plan: its records are appended, never paired, so its count is
    // stated directly.
    if (netsCreated > 0) {
        const QString header = QStringLiteral("Nets6/Header");
        if (!cfb.contains(header)) {
            ctx.fail(QStringLiteral("%1: the container carries no %1 to state the new net count "
                                    "(%2) — REFUSED rather than writing a stream whose count "
                                    "nothing declares")
                         .arg(header)
                         .arg(nets6.bodies.size()));
        } else {
            QByteArray data(4, '\0');
            putU32(data, 0, quint32(nets6.bodies.size()));
            overrides.insert(header, data);
        }
    }
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }

    // ------------------------------------------- the streams carried unchanged
    if (classes6.framed && classesUpdated == 0)
        ctx.name(QStringLiteral("Classes6/Data: %1 record(s) carried unchanged — the class "
                                "membership already matches the document (a changed one IS "
                                "written: the M keys are rebuilt in place before '|SELECTED=')")
                     .arg(classes6.count()));
    if (polygons6.framed)
        ctx.name(QStringLiteral("Polygons6/Data: %1 record(s) carried unchanged — the document now "
                                "reads an imported pour's OUTLINE and name out of this record "
                                "(pcb.zone.contour / pcb.zone, PCB-A4), but not the pour's own "
                                "settings (GRIDSIZE, TRACKWIDTH, HATCHSTYLE, POURINDEX, "
                                "AREATHRESHOLD…): re-synthesising the record from the outline would "
                                "invent those, so the source bytes are carried. Their NET indices "
                                "are carried too: a net RENAME keeps them true (the file refers to "
                                "nets by index) and a CREATED net is appended after them")
                     .arg(polygons6.count()));
    if (!arcs6.source.isEmpty())
        ctx.name(QStringLiteral("Arcs6/Data: an arc is never PATCHED — an edited one is refused "
                                "(the reader keeps a 16-segment outline, not the record); a "
                                "deleted one follows its net%1")
                     .arg(arcPlan.deleted > 0 ? QStringLiteral(" (this export deleted %1)")
                                                    .arg(arcPlan.deleted)
                                              : QString()));
    if (!fillPlan.created && !fillUpdated && !fills6.source.isEmpty())
        ctx.name(QStringLiteral("Fills6/Data: %1 record(s) carried unchanged — a fill is written "
                                "only when the document CREATES one, by cloning one of these "
                                "records; an edited fill is refused")
                     .arg(fills6.count()));
    if (!regions6.source.isEmpty()) {
        if (poursRewritten > 0)
            ctx.name(QStringLiteral("Regions6/Data: %1 pour(s) REWRITTEN from the document's fill (%2), %3 "
                                    "record(s) created, %4 deleted — each record keeps its own property block, "
                                    "and a piece the carve ADDED clones the pour's first record (SUBPOLYINDEX / "
                                    "UNIONINDEX / ARCRESOLUTION / ISSHAPEBASED / CAVITYHEIGHT are the file's, not "
                                    "this writer's); %5 pour(s) carried unchanged")
                         .arg(poursRewritten)
                         .arg(pourNotes.join(QLatin1String("; ")))
                         .arg(regionCreated)
                         .arg(regionDeleted)
                         .arg(poursCarried));
        else
            ctx.name(QStringLiteral("Regions6/Data: %1 record(s) carried unchanged — the fill of %2 pour(s) is "
                                    "still the file's, byte for byte (a pour the document CARVES is written "
                                    "from the document instead)")
                         .arg(regions6.framed ? regions6.count() : 0)
                         .arg(poursCarried));
    }
    if (createdRecords > 0)
        ctx.name(QStringLiteral("%1 record(s) CREATED by cloning a record of the same stream: the "
                                "bytes this writer does not model come from the board, not from "
                                "zeros — a created object therefore needs a record to clone")
                     .arg(createdRecords));
    if (deletedRecords > 0)
        ctx.name(QStringLiteral("%1 record(s) DELETED because the document no longer holds their "
                                "object (and their storage Header now states the new count)")
                     .arg(deletedRecords));
    if (netsRenamed > 0)
        ctx.name(QStringLiteral("%1 net(s) RENAMED in Nets6 from the objects that sit on them")
                     .arg(netsRenamed));
    if (netsCreated > 0)
        ctx.name(QStringLiteral("%1 net record(s) CREATED in Nets6 for a net the document names and "
                                "the file did not have — APPENDED, so no existing index moved; the "
                                "record is the key skeleton every net record of this stream agrees "
                                "on (no *_MRWIDTH table: those are the donor's widths) and its "
                                "UNIQUEID is DERIVED from the source's sha256 and the net name, "
                                "because a cloned id would collide")
                     .arg(netsCreated));
    if (classesUpdated > 0)
        ctx.name(QStringLiteral("%1 Classes6 record(s) REWRITTEN: the class membership follows the "
                                "document (the M keys in place, every other key byte-identical)")
                     .arg(classesUpdated));

    // ------------------------------------------------------- the new container
    std::vector<altium::CfbStreamBytes> outStreams;
    const QStringList paths = cfb.paths();
    for (const QString& path : paths) {
        const auto it = streams.constFind(path);
        const auto ov = overrides.constFind(path);
        altium::CfbStreamBytes entry;
        entry.path = path;
        if (ov != overrides.constEnd())
            entry.data = *ov;
        else
            entry.data = it == streams.constEnd() ? cfb.stream(path) : it->bytes();
        if (entry.data == cfb.stream(path))
            res.streamsIdentical += 1;
        outStreams.push_back(entry);
    }
    res.streams = int(outStreams.size());

    QByteArray written;
    QString writeError;
    if (!altium::writeCfb(outStreams, written, writeError)) {
        res.error = QStringLiteral("the compound document could not be built: %1").arg(writeError);
        return res;
    }
    // Read the container back with our own reader before it reaches the disk:
    // a writer that produced a container its own reader cannot open would
    // otherwise look like a success.
    {
        altium::Cfb check;
        QString err;
        if (!check.open(written, err)) {
            res.error = QStringLiteral("the container written back does not open (%1) — nothing "
                                       "was saved")
                            .arg(err);
            return res;
        }
        for (const altium::CfbStreamBytes& e : outStreams) {
            if (check.stream(e.path) != e.data) {
                res.error = QStringLiteral("stream %1 does not read back identically — nothing "
                                           "was saved")
                                .arg(e.path);
                return res;
            }
        }
    }

    QFile out(outPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.error = QStringLiteral("cannot write %1: %2").arg(outPath, out.errorString());
        return res;
    }
    if (out.write(written) != written.size()) {
        res.error = QStringLiteral("cannot write %1: %2").arg(outPath, out.errorString());
        out.remove();
        return res;
    }
    out.close();

    res.ok = true;
    res.bytes = written.size();
    res.outDigest = QString::fromLatin1(
        QCryptographicHash::hash(written, QCryptographicHash::Sha256).toHex());
    res.named = ctx.named;
    res.recordsUpdated = tracks6.updated + vias6.updated + pads6.updated + texts6.updated
                         + rules6.updated + components6.updated + classes6.updated;
    res.recordsCreated = createdRecords + netsCreated;
    res.recordsDeleted = deletedRecords;
    const auto line = [&res](const Stream& s, const char* what) {
        if (s.updated > 0)
            res.carried.append(QStringLiteral("%1: %2 of %3 record(s) rewritten (%4)")
                                   .arg(s.path)
                                   .arg(s.updated)
                                   .arg(s.count())
                                   .arg(QString::fromLatin1(what)));
    };
    line(tracks6, "track layer/net/ends/width");
    line(vias6, "via net/position/diameter/layers/drill");
    line(pads6, "pad position/net/drill");
    line(texts6, "text position/height/rotation/string");
    line(rules6, "design rule fields and parameters");
    line(components6, "component origin X/Y and rotation");
    line(classes6, "class membership (the M keys)");
    if (createdRecords > 0)
        res.carried.append(QStringLiteral("%1 record(s) created (cloned from the board's own "
                                          "records)")
                               .arg(createdRecords));
    if (deletedRecords > 0)
        res.carried.append(QStringLiteral("%1 record(s) deleted with their object")
                               .arg(deletedRecords));
    if (netsRenamed > 0)
        res.carried.append(QStringLiteral("%1 net(s) renamed in Nets6").arg(netsRenamed));
    return res;
}

} // namespace viki
