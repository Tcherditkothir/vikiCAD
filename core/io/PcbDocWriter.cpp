#include "PcbDocWriter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonValue>
#include <QVector>

#include "doc/Annotations.h"
#include "doc/Entities.h"
#include "doc/EntitiesEx.h"
#include "io/altium/Cfb.h"
#include "io/altium/CfbWriter.h"
#include "pcb/ClearanceMatrix.h"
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

// ------------------------------------------------------------------ ASCII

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

void patchTrack(Stream& s, int i, const Entity& e, Ctx& ctx)
{
    QByteArray& sub = s.subs[i][0];
    const auto* pl = dynamic_cast<const PolylineEntity*>(&e);
    if (!pl || pl->vertices().size() != 2 || sub.size() < 33) {
        ctx.name(QStringLiteral("%1: object %2 is not a 2-point track in the document — "
                                "carried unchanged, its edit is NOT carried")
                     .arg(s.path)
                     .arg(i));
        return;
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
                     .arg(s.path)
                     .arg(i)
                     .arg(extraString(e, "pcb.net")));
        return;
    }
    if (int(rd16(sub, 3)) != net) {
        putU16(sub, 3, quint16(net));
        changed = true;
    }
    changed |= patchPoint(sub, 13, pl->vertices()[0].pos);
    changed |= patchPoint(sub, 21, pl->vertices()[1].pos);
    changed |= patchI32(sub, 29, units(pl->width()));
    if (changed)
        s.updated += 1;
}

void patchVia(Stream& s, int i, const Entity& e, Ctx& ctx)
{
    QByteArray& sub = s.subs[i][0];
    const auto* c = dynamic_cast<const CircleEntity*>(&e);
    if (!c || sub.size() < 31) {
        ctx.name(QStringLiteral("%1: object %2 is not a circular via in the document — "
                                "carried unchanged, its edit is NOT carried")
                     .arg(s.path)
                     .arg(i));
        return;
    }
    bool changed = false;
    bool unknown = false;
    const int net = netIndexOf(e, ctx, &unknown);
    if (unknown) {
        ctx.fail(QStringLiteral("%1 record %2: the document puts this via on net '%3', which "
                                "Nets6 does not list — REFUSED")
                     .arg(s.path)
                     .arg(i)
                     .arg(extraString(e, "pcb.net")));
        return;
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
    if (changed)
        s.updated += 1;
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

    // Records and objects pair in FILE ORDER: the importer creates one entity
    // per record, in file order, and nothing reorders them. A disagreement is a
    // refusal — guessing which record an object came from would be worse.
    struct Slot {
        const Stream* stream;
        const char* what;
        int objects;
    };
    const QVector<Slot> counts{
        {&tracks6, "track(s)", groups.value(QStringLiteral("track")).size()},
        {&vias6, "via(s)", groups.value(QStringLiteral("via")).size()},
        {&pads6, "pad(s)", groups.value(QStringLiteral("pad")).size()},
        {&texts6, "text(s)", texts.size()},
    };
    for (const Slot& slot : counts) {
        if (slot.stream->source.isEmpty() || !slot.stream->framed)
            continue; // carried unchanged, already named below
        if (slot.stream->count() != slot.objects) {
            ctx.fail(QStringLiteral("%1: the file has %2 %3 and the document holds %4 — an "
                                    "object was added or deleted since the import, and this "
                                    "writer does not create or delete records yet; the export "
                                    "REFUSES rather than silently losing or resurrecting one")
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

    // --------------------------------------------------------------- patches
    const QVector<const Entity*> trackObjs = groups.value(QStringLiteral("track"));
    for (int i = 0; i < trackObjs.size(); ++i)
        patchTrack(tracks6, i, *trackObjs.at(i), ctx);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    const QVector<const Entity*> viaObjs = groups.value(QStringLiteral("via"));
    for (int i = 0; i < viaObjs.size(); ++i)
        patchVia(vias6, i, *viaObjs.at(i), ctx);
    if (ctx.failed()) {
        res.error = ctx.error;
        return res;
    }
    const QVector<const Entity*> padObjs = groups.value(QStringLiteral("pad"));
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

    // ------------------------------------------- the streams carried unchanged
    if (components6.framed)
        ctx.name(QStringLiteral("Components6/Data: %1 record(s) carried unchanged — the "
                                "ORIGIN/rotation of a moved part is not written back yet (its "
                                "pads and texts are); named gap")
                     .arg(components6.count()));
    if (classes6.framed)
        ctx.name(QStringLiteral("Classes6/Data: %1 record(s) carried unchanged — a net-class "
                                "edit is not written back yet; named gap")
                     .arg(classes6.count()));
    if (nets6.framed)
        ctx.name(QStringLiteral("Nets6/Data: %1 record(s) carried unchanged — a renamed net is "
                                "not written back yet; named gap")
                     .arg(nets6.count()));
    if (polygons6.framed)
        ctx.name(QStringLiteral("Polygons6/Data: %1 record(s) carried unchanged — a pour "
                                "definition is not written back yet; named gap")
                     .arg(polygons6.count()));
    for (const Stream* s : {&arcs6, &fills6, &regions6}) {
        if (s->source.isEmpty())
            continue;
        if (!s->framed) {
            ctx.name(QStringLiteral("%1: this writer cannot frame its records — carried "
                                    "unchanged, and an edit to it is NOT carried")
                         .arg(s->path));
            continue;
        }
        ctx.name(QStringLiteral("%1: %2 record(s) carried unchanged — an arc / fill / pour is "
                                "not rebuilt from the reader's outline, so an edit to one would "
                                "NOT be carried (named gap; the round trip is exact)")
                     .arg(s->path)
                     .arg(s->count()));
    }

    // ------------------------------------------------------- the new container
    std::vector<altium::CfbStreamBytes> outStreams;
    const QStringList paths = cfb.paths();
    for (const QString& path : paths) {
        const auto it = streams.constFind(path);
        altium::CfbStreamBytes entry;
        entry.path = path;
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
                         + rules6.updated;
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
    return res;
}

} // namespace viki
