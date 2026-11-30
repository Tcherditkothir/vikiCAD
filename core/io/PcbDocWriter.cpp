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
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }

    // ------------------------------------------- the streams carried unchanged
    if (classes6.framed)
        ctx.name(QStringLiteral("Classes6/Data: %1 record(s) carried unchanged — a net-class "
                                "membership edit is not written back yet; named gap")
                     .arg(classes6.count()));
    if (polygons6.framed)
        ctx.name(QStringLiteral("Polygons6/Data: %1 record(s) carried unchanged — a pour "
                                "definition is not written back yet; named gap")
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
    if (!regions6.source.isEmpty())
        ctx.name(QStringLiteral("Regions6/Data: %1 record(s) carried unchanged — a region / pour "
                                "outline edit is not carried (named gap; the round trip is "
                                "exact)")
                     .arg(regions6.framed ? regions6.count() : 0));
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
                         + rules6.updated + components6.updated;
    res.recordsCreated = createdRecords;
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
    line(vias6, "via net/position/diameter/layers");
    line(pads6, "pad position");
    line(texts6, "text position/height/rotation/string");
    line(rules6, "design rule fields and parameters");
    line(components6, "component origin X/Y and rotation");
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
