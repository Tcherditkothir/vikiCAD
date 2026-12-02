#include "io/altium/PcbLibIo.h"

#include "io/altium/Cfb.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>

#include <zlib.h>

// See io/altium/PcbLibIo.h for the container layout, the record framing and the
// measurements this reader is built on. The field offsets are the ones the
// .PcbDoc reader decodes (io/PcbDocIo.cpp, io/PcbDocPadStack.h); the record
// type codes and the sub-record counts are those of KiCad 9's
// altium_parser_pcb.h / altium_pcb.cpp (ParseFootprint), the third-party judge
// for this format.
namespace viki {
namespace {

// Coordinates are int32 in 1/10 000 mil, exactly as in every other Altium
// stream this project reads.
constexpr double kUnitMm = 0.0254 * 1e-4;

// The leading record of `<footprint>/Data` is `u32 length`, then this type byte,
// then the footprint name — not one of the ALTIUM_RECORD codes.
constexpr int kRecordFootprintName = 0x11;

int byteAt(const QByteArray& d, int o) { return quint8(d.at(o)); }

// The FileHeader of a version-5 library is UTF-16 ("PCB Library"). The marker is
// spelled as a char array on purpose: inside a string literal the escape
// "\x00B" swallows the B into the escape value (0x0B), so the marker would test
// something else than it appears to.
bool hasUtf16LibraryMarker(const QByteArray& header)
{
    static const char kMarker[] = {'P', 0, 'C', 0, 'B', 0, ' ', 0, 'L', 0, 'i', 0, 'b', 0};
    return header.contains(QByteArray(kMarker, int(sizeof(kMarker))));
}

bool fits(const QByteArray& d, int o, int n)
{
    return o >= 0 && n >= 0 && o <= d.size() && n <= d.size() - o;
}

qint32 s32(const QByteArray& d, int o)
{
    if (!fits(d, o, 4))
        return 0;
    return qint32(altium::rd32(d, o));
}

quint16 u16(const QByteArray& d, int o)
{
    if (!fits(d, o, 2))
        return 0;
    return altium::rd16(d, o);
}

double f64(const QByteArray& d, int o)
{
    if (!fits(d, o, 8))
        return 0.0;
    double v = 0.0;
    std::memcpy(&v, d.constData() + o, 8);
    return v;
}

Vec2d pointMm(const QByteArray& d, int o)
{
    return Vec2d{s32(d, o) * kUnitMm, s32(d, o + 4) * kUnitMm};
}

// One length-prefixed sub-record starting at `off`; advances `off` past it.
// Returns false when the length runs past the buffer. Same framing as the
// .PcbDoc reader's takeSub (u8 type + u32 length per record, then the same per
// sub-record) — kept here rather than shared because PcbDocIo's copy is
// file-local and pointing it at this one is not this card's business.
bool takeSub(const QByteArray& data, int& off, QByteArray& out)
{
    if (off + 4 > data.size())
        return false;
    const int len = int(altium::rd32(data, off));
    off += 4;
    if (len < 0 || len > data.size() - off)
        return false;
    out = data.mid(off, len);
    off += len;
    return true;
}

// How many length-prefixed sub-records a record of this type carries. -1 means
// "a type this reader does not know" — named, never guessed.
int subRecordCount(int type)
{
    switch (type) {
    case 1:  return 1; // arc
    case 2:  return 6; // pad
    case 3:  return 1; // via
    case 4:  return 1; // track
    case 5:  return 2; // text: the object, then the string
    case 6:  return 1; // fill
    case 11: return 1; // region
    case 12: return 1; // 3D model
    default: return -1;
    }
}

const char* recordKindName(int type)
{
    switch (type) {
    case 1:  return "arc";
    case 2:  return "pad";
    case 3:  return "via";
    case 4:  return "track";
    case 5:  return "text";
    case 6:  return "fill";
    case 11: return "region";
    case 12: return "model";
    default: return "unknown";
    }
}

// "|KEY=VALUE|KEY=VALUE|" — the frame Nets6/Classes6/Polygons6 and the
// `Parameters` streams share (u32 length, then the record).
QHash<QString, QString> propsOf(const QByteArray& rec)
{
    QHash<QString, QString> out;
    const QList<QByteArray> parts = rec.split('|');
    for (const QByteArray& part : parts) {
        const int eq = part.indexOf('=');
        if (eq <= 0)
            continue;
        out.insert(QString::fromLatin1(part.left(eq)).toUpper(),
                   QString::fromLatin1(part.mid(eq + 1)));
    }
    return out;
}

// Altium lengths are text with a unit: "70.8661mil", "1.8mm", "0.07in".
double lengthMm(const QString& raw)
{
    QString s = raw.trimmed();
    if (s.isEmpty())
        return 0.0;
    double scale = 0.0254; // mil, the unit Altium writes by default
    if (s.endsWith(QLatin1String("mil"), Qt::CaseInsensitive)) {
        s.chop(3);
    } else if (s.endsWith(QLatin1String("mm"), Qt::CaseInsensitive)) {
        s.chop(2);
        scale = 1.0;
    } else if (s.endsWith(QLatin1String("in"), Qt::CaseInsensitive)) {
        s.chop(2);
        scale = 25.4;
    }
    bool ok = false;
    const double v = s.trimmed().toDouble(&ok);
    return ok ? v * scale : 0.0;
}

// zlib inflate of `in` starting at `skip`, growing the output as needed. The
// .IntLib streams carry no length prefix of their own, so the size is not known
// in advance — the only way in is to decompress.
bool inflateAt(const QByteArray& in, int skip, QByteArray& out, QString& error)
{
    if (skip < 0 || skip >= in.size()) {
        error = QStringLiteral("nothing to inflate at offset %1").arg(skip);
        return false;
    }
    z_stream zs{};
    if (inflateInit(&zs) != Z_OK) {
        error = QStringLiteral("zlib initialisation failed");
        return false;
    }
    zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(in.constData()) + skip);
    zs.avail_in = uInt(in.size() - skip);

    QByteArray buf;
    char chunk[1 << 16];
    bool ok = false;
    for (;;) {
        zs.next_out = reinterpret_cast<Bytef*>(chunk);
        zs.avail_out = uInt(sizeof(chunk));
        const int rc = inflate(&zs, Z_NO_FLUSH);
        if (rc != Z_OK && rc != Z_STREAM_END) {
            error = QStringLiteral("zlib: %1 (code %2)")
                        .arg(QString::fromLatin1(zs.msg ? zs.msg : "inflate failed"))
                        .arg(rc);
            inflateEnd(&zs);
            return false;
        }
        buf.append(chunk, int(sizeof(chunk)) - int(zs.avail_out));
        if (rc == Z_STREAM_END) {
            ok = true;
            break;
        }
        if (zs.avail_in == 0 && zs.avail_out != 0) {
            error = QStringLiteral("zlib: the stream ends before its terminator");
            break;
        }
    }
    inflateEnd(&zs);
    if (!ok)
        return false;
    out = buf;
    return true;
}

// An .IntLib stream is one prefix byte (0x02 on the measured file) followed by
// zlib. The prefix is not assumed: both offsets are tried and the one whose
// output starts with the MS-CFB signature wins.
bool inflateStream(const QByteArray& in, QByteArray& out, QString& error, int& usedSkip)
{
    for (const int skip : {0, 1, 2}) {
        if (skip >= in.size())
            continue;
        QByteArray candidate;
        QString why;
        if (!inflateAt(in, skip, candidate, why))
            continue;
        if (altium::Cfb::looksLike(candidate)) {
            out = candidate;
            usedSkip = skip;
            return true;
        }
    }
    error = QStringLiteral("the stream is not a zlib-deflated MS-CFB container "
                           "(tried offsets 0, 1 and 2)");
    return false;
}

// Root-level storages that hold a `<name>/Data` stream and are not one of the
// library's own: FileVersionInfo, Library (the layer stack), and anything
// nested deeper. Directory order, which is the order the container lists.
QStringList footprintStorages(const altium::Cfb& cfb)
{
    static const QSet<QString> kNotFootprints{
        QStringLiteral("FileVersionInfo"),
        QStringLiteral("Library"),
    };
    QStringList out;
    for (const QString& path : cfb.paths()) {
        const QStringList parts = path.split(QLatin1Char('/'));
        if (parts.size() != 2 || parts.at(1) != QLatin1String("Data"))
            continue;
        if (kNotFootprints.contains(parts.at(0)))
            continue;
        out.append(parts.at(0));
    }
    return out;
}

// `<footprint>/Data`: the name record, then the records. Landing exactly on the
// stream size is the proof the framing is right — a stream that does not land
// there is reported, never read past.
void parseFootprintData(const QByteArray& data, PcbLibFootprint& fp, QStringList& warnings,
                        PcbLibStats& stats)
{
    const auto warn = [&warnings](const QString& w) { warnings.append(w); };
    const QString where = QStringLiteral("PcbLib: '%1'").arg(fp.name);

    if (data.size() < 5) {
        warn(QStringLiteral("%1: the Data stream is %2 bytes — no name record")
                 .arg(where)
                 .arg(data.size()));
        return;
    }

    int off = 0;
    QByteArray nameRec;
    if (!takeSub(data, off, nameRec)) {
        warn(QStringLiteral("%1: the name record overruns the stream").arg(where));
        return;
    }
    if (!nameRec.isEmpty() && byteAt(nameRec, 0) != kRecordFootprintName)
        warn(QStringLiteral("%1: the leading record has type 0x%2, expected 0x11 (the footprint "
                            "name) — the records after it are still read")
                 .arg(where)
                 .arg(byteAt(nameRec, 0), 2, 16, QLatin1Char('0')));
    const QString statedName = QString::fromLatin1(nameRec.mid(1));
    if (!statedName.isEmpty() && statedName.compare(fp.name, Qt::CaseInsensitive) != 0)
        warn(QStringLiteral("%1: the stream names itself '%2'").arg(where, statedName));

    while (off < data.size()) {
        const int type = byteAt(data, off);
        const int at = off;
        off += 1;
        const int count = subRecordCount(type);
        if (count < 0) {
            warn(QStringLiteral("%1: record type %2 (%3) at offset %4 is not a record this "
                                "reader knows — the records after it are not read")
                     .arg(where)
                     .arg(type)
                     .arg(QString::fromLatin1(recordKindName(type)))
                     .arg(at));
            break;
        }
        QVector<QByteArray> subs;
        bool truncated = false;
        for (int i = 0; i < count; ++i) {
            QByteArray sub;
            if (!takeSub(data, off, sub)) {
                truncated = true;
                break;
            }
            subs.append(sub);
        }
        if (truncated) {
            warn(QStringLiteral("%1: truncated %2 record at offset %3 — the records after it "
                                "are not read")
                     .arg(where, QString::fromLatin1(recordKindName(type)))
                     .arg(at));
            break;
        }

        switch (type) {
        case 1: { // arc
            const QByteArray& s = subs.at(0);
            if (s.size() < 45) {
                warn(QStringLiteral("%1: arc sub-record is %2 bytes (at least 45 needed) — "
                                    "arc skipped")
                         .arg(where)
                         .arg(s.size()));
                fp.skippedRecords += 1;
                break;
            }
            PcbLibArc a;
            a.layer = byteAt(s, 0);
            a.center = pointMm(s, 13);
            a.radius = double(quint32(altium::rd32(s, 21))) * kUnitMm;
            a.startDeg = f64(s, 25);
            a.endDeg = f64(s, 33);
            a.width = double(quint32(altium::rd32(s, 41))) * kUnitMm;
            fp.arcs.push_back(a);
            stats.arcs += 1;
            break;
        }
        case 2: { // pad — sub-record 5 is the drawn geometry
            const QByteArray& s1 = subs.at(0);
            const QByteArray& s5 = subs.at(4);
            if (s5.size() < 49) {
                warn(QStringLiteral("%1: pad sub-record 5 is %2 bytes (at least 49 needed) — "
                                    "pad skipped")
                         .arg(where)
                         .arg(s5.size()));
                fp.skippedRecords += 1;
                break;
            }
            PcbLibPad p;
            // Pad designator: u8 length, then the characters.
            if (!s1.isEmpty()) {
                const int n = std::min(int(byteAt(s1, 0)), int(s1.size()) - 1);
                p.designator = QString::fromLatin1(s1.mid(1, std::max(0, n)));
            }
            p.layer = byteAt(s5, 0);
            p.position = pointMm(s5, 13);
            p.topSize = Vec2d{s32(s5, 21) * kUnitMm, s32(s5, 25) * kUnitMm};
            p.midSize = Vec2d{s32(s5, 29) * kUnitMm, s32(s5, 33) * kUnitMm};
            p.botSize = Vec2d{s32(s5, 37) * kUnitMm, s32(s5, 41) * kUnitMm};
            p.holeSize = double(quint32(altium::rd32(s5, 45))) * kUnitMm;
            p.shape = byteAt(s5, 49);
            if (s5.size() >= 60)
                p.rotationDeg = f64(s5, 52);
            if (s5.size() >= 63) {
                p.plated = byteAt(s5, 60) != 0;
                p.padMode = byteAt(s5, 62);
            }
            if (s5.size() >= 94) {
                p.pasteExpansion = s32(s5, 86) * kUnitMm;
                p.solderExpansion = s32(s5, 90) * kUnitMm;
            }
            if (s5.size() >= 103) {
                p.pasteMode = byteAt(s5, 101);
                p.solderMode = byteAt(s5, 102);
            }
            if (s5.size() >= 114)
                p.holeRotationDeg = f64(s5, 110);
            if (s5.size() >= 120) {
                p.toLayer = byteAt(s5, 114);
                p.fromLayer = byteAt(s5, 117);
            }
            // A pad with no designator is a custom-shape placeholder or a
            // mechanical pad; it is kept (it is geometry) and named as such.
            if (p.designator.isEmpty())
                p.designator = QStringLiteral("(unnumbered)");
            fp.pads.push_back(p);
            stats.pads += 1;
            break;
        }
        case 3:
            // A via in a library footprint carries no geometry a placement
            // needs beyond the pad it lands on; counted, and said out loud once.
            fp.skippedRecords += 1;
            break;
        case 4: { // track
            const QByteArray& s = subs.at(0);
            if (s.size() < 33) {
                warn(QStringLiteral("%1: track sub-record is %2 bytes (at least 33 needed) — "
                                    "track skipped")
                         .arg(where)
                         .arg(s.size()));
                fp.skippedRecords += 1;
                break;
            }
            PcbLibTrack t;
            t.layer = byteAt(s, 0);
            t.start = pointMm(s, 13);
            t.end = pointMm(s, 21);
            t.width = double(quint32(altium::rd32(s, 29))) * kUnitMm;
            fp.tracks.push_back(t);
            stats.tracks += 1;
            break;
        }
        case 5: { // text: sub-record 1 the object, sub-record 2 the string
            const QByteArray& s1 = subs.at(0);
            const QByteArray& s2 = subs.at(1);
            if (s1.size() < 35) {
                warn(QStringLiteral("%1: text sub-record is %2 bytes (at least 35 needed) — "
                                    "text skipped")
                         .arg(where)
                         .arg(s1.size()));
                fp.skippedRecords += 1;
                break;
            }
            PcbLibText t;
            t.layer = byteAt(s1, 0);
            t.position = pointMm(s1, 13);
            t.height = std::abs(s32(s1, 21)) * kUnitMm;
            t.rotationDeg = f64(s1, 27);
            if (!s2.isEmpty()) {
                const int n = std::min(int(byteAt(s2, 0)), int(s2.size()) - 1);
                t.text = QString::fromLatin1(s2.mid(1, std::max(0, n)));
            }
            if (t.text.isEmpty())
                break; // no word, no text: nothing to draw
            fp.texts.push_back(t);
            stats.texts += 1;
            break;
        }
        case 6: { // fill
            const QByteArray& s = subs.at(0);
            if (s.size() < 37) {
                warn(QStringLiteral("%1: fill sub-record is %2 bytes (at least 37 needed) — "
                                    "fill skipped")
                         .arg(where)
                         .arg(s.size()));
                fp.skippedRecords += 1;
                break;
            }
            PcbLibFill f;
            f.layer = byteAt(s, 0);
            f.corner1 = pointMm(s, 13);
            f.corner2 = pointMm(s, 21);
            f.rotationDeg = f64(s, 29);
            fp.fills.push_back(f);
            stats.fills += 1;
            break;
        }
        case 11: { // region
            const QByteArray& s = subs.at(0);
            if (s.size() < 22) {
                warn(QStringLiteral("%1: region sub-record is %2 bytes (at least 22 needed) — "
                                    "region skipped")
                         .arg(where)
                         .arg(s.size()));
                fp.skippedRecords += 1;
                break;
            }
            PcbLibRegion r;
            r.layer = byteAt(s, 0);
            r.holes = u16(s, 14);
            const int propsLen = int(altium::rd32(s, 18));
            int o = 22 + propsLen;
            if (propsLen < 0 || o > s.size()) {
                warn(QStringLiteral("%1: region property block overruns its record — region "
                                    "skipped")
                         .arg(where));
                fp.skippedRecords += 1;
                break;
            }
            // The outline is the first ring; the holes follow it and are only
            // counted here (a library footprint's holes are drawn by the ring
            // that contains them, and this reader does not build a fill).
            if (o + 4 > s.size()) {
                warn(QStringLiteral("%1: region carries no outline ring").arg(where));
                fp.skippedRecords += 1;
                break;
            }
            const int n = int(altium::rd32(s, o));
            o += 4;
            if (n < 0 || o + n * 16 > s.size()) {
                warn(QStringLiteral("%1: region outline overruns its record — region skipped")
                         .arg(where));
                fp.skippedRecords += 1;
                break;
            }
            r.outline.reserve(size_t(n));
            for (int i = 0; i < n; ++i) {
                r.outline.push_back(Vec2d{f64(s, o) * kUnitMm, f64(s, o + 8) * kUnitMm});
                o += 16;
            }
            fp.regions.push_back(std::move(r));
            stats.regions += 1;
            break;
        }
        case 12: { // 3D body — the MODEL as a reference, never as geometry
            const QByteArray& s = subs.at(0);
            PcbLibModel m;
            if (s.size() < 22) {
                warn(QStringLiteral("%1: model sub-record is %2 bytes (at least 22 needed) — "
                                    "the model is counted but its reference is dropped")
                         .arg(where)
                         .arg(s.size()));
                fp.skippedRecords += 1;
                break;
            }
            // sub-record: skip 7, component u16, skip 9, then a property block
            // (u32 length + "|KEY=VALUE|…"), exactly as ComponentsBodies6 states it.
            const int propsLen = int(altium::rd32(s, 18));
            if (propsLen > 0 && 22 + propsLen <= s.size()) {
                const QHash<QString, QString> props = propsOf(s.mid(22, propsLen));
                m.name = props.value(QStringLiteral("MODEL.NAME")).trimmed();
                m.id = props.value(QStringLiteral("MODELID")).trimmed();
                m.embedded =
                    props.value(QStringLiteral("MODEL.EMBED")).compare(QLatin1String("TRUE"),
                                                                       Qt::CaseInsensitive)
                    == 0;
                m.checksum = props.value(QStringLiteral("MODEL.CHECKSUM")).toUInt();
                m.offset2d = Vec2d{lengthMm(props.value(QStringLiteral("MODEL.2D.X"))),
                                   lengthMm(props.value(QStringLiteral("MODEL.2D.Y")))};
                m.rotation2d = props.value(QStringLiteral("MODEL.2D.ROTATION")).toDouble();
                m.rotX = props.value(QStringLiteral("MODEL.3D.ROTX")).toDouble();
                m.rotY = props.value(QStringLiteral("MODEL.3D.ROTY")).toDouble();
                m.rotZ = props.value(QStringLiteral("MODEL.3D.ROTZ")).toDouble();
                m.dz = lengthMm(props.value(QStringLiteral("MODEL.3D.DZ")));
                m.modelType = props.value(QStringLiteral("MODEL.MODELTYPE")).toInt();
            } else {
                warn(QStringLiteral("%1: model sub-record carries no property block — the 3D "
                                    "body is counted but unnamed")
                         .arg(where));
            }
            fp.models.push_back(std::move(m));
            stats.models += 1;
            break;
        }
        default:
            break;
        }
    }
    stats.skippedRecords += fp.skippedRecords;

    if (off != data.size())
        warn(QStringLiteral("%1: the record framing does not land on the Data stream size "
                            "(%2 of %3 bytes read)")
                 .arg(where)
                 .arg(off)
                 .arg(data.size()));
}

// Reads the footprints of ONE .PcbLib container and appends them.
void readLibraryContainer(const altium::Cfb& cfb, PcbLibLibrary& lib)
{
    const QStringList storages = footprintStorages(cfb);
    if (storages.isEmpty()) {
        lib.warnings.append(QStringLiteral("PcbLib: no footprint storage (a '<name>/Data' "
                                           "stream) in this container"));
        return;
    }
    for (const QString& name : storages) {
        PcbLibFootprint fp;
        fp.name = name;
        fp.anchor = Vec2d{0.0, 0.0};

        const QByteArray params = cfb.stream(name + QStringLiteral("/Parameters"));
        if (!params.isEmpty()) {
            int po = 0;
            QByteArray rec;
            if (takeSub(params, po, rec)) {
                const QHash<QString, QString> props = propsOf(rec);
                fp.statedPattern = props.value(QStringLiteral("PATTERN"));
                fp.description = props.value(QStringLiteral("DESCRIPTION"));
                fp.heightMm = lengthMm(props.value(QStringLiteral("HEIGHT")));
            }
        }
        if (fp.statedPattern.isEmpty())
            lib.warnings.append(
                QStringLiteral("PcbLib: '%1' states no PATTERN in its Parameters stream").arg(name));
        else if (fp.statedPattern.compare(name, Qt::CaseInsensitive) != 0)
            lib.warnings.append(QStringLiteral("PcbLib: storage '%1' states PATTERN '%2'")
                                    .arg(name, fp.statedPattern));

        const QByteArray data = cfb.stream(name + QStringLiteral("/Data"));
        if (data.isEmpty()) {
            lib.warnings.append(QStringLiteral("PcbLib: '%1' has an empty Data stream — no "
                                               "geometry")
                                    .arg(name));
            continue;
        }
        parseFootprintData(data, fp, lib.warnings, lib.stats);

        // The 3D bodies' bytes: `Library/Models/Data` is one property record per
        // model (EMBED / ID / ROT* / DZ / CHECKSUM / NAME) and the body itself is
        // the stream `Library/Models/<n>`, zlib-deflated. The record in the
        // footprint names the model; the stream is what travels with it. Both are
        // linked here, by ID first (what the file states) and by index second.
        if (!fp.models.empty()) {
            QStringList modelProps;
            QByteArray table = cfb.stream(QStringLiteral("Library/Models/Data"));
            int to = 0;
            QByteArray rec;
            while (!table.isEmpty() && takeSub(table, to, rec))
                modelProps.append(QString::fromLatin1(rec));
            for (size_t k = 0; k < fp.models.size(); ++k) {
                PcbLibModel& m = fp.models[k];
                for (const QString& text : modelProps) {
                    const QHash<QString, QString> props = propsOf(text.toLatin1());
                    if (m.id.isEmpty()
                        || props.value(QStringLiteral("ID")).compare(m.id,
                                                                    Qt::CaseInsensitive)
                               != 0)
                        continue;
                    if (!m.embedded)
                        m.embedded = props.value(QStringLiteral("EMBED"))
                                         .compare(QLatin1String("TRUE"), Qt::CaseInsensitive)
                                     == 0;
                    if (m.name.isEmpty())
                        m.name = props.value(QStringLiteral("NAME")).trimmed();
                    break;
                }
                const QString path = QStringLiteral("Library/Models/%1").arg(k);
                if (cfb.contains(path)) {
                    const QByteArray body = cfb.stream(path);
                    m.streamPath = path;
                    m.streamBytes = int(body.size());
                    m.streamCompressed = body.size() > 1 && quint8(body.at(0)) == 0x78;
                    m.body = body; // carried so a writer can put the same body back
                } else if (m.embedded) {
                    lib.warnings.append(
                        QStringLiteral("PcbLib: '%1': model '%2' states EMBED but the container "
                                       "carries no '%3' — the reference is kept, the body is "
                                       "not there")
                            .arg(name, m.name.isEmpty() ? m.id : m.name, path));
                }
            }
        }

        // The Header stream carries the record count; a disagreement is a
        // framing signal, so it is said rather than swallowed.
        const QByteArray header = cfb.stream(name + QStringLiteral("/Header"));
        if (header.size() >= 4) {
            const int stated = int(altium::rd32(header, 0));
            const int read = int(fp.pads.size() + fp.tracks.size() + fp.arcs.size()
                                 + fp.fills.size() + fp.regions.size() + fp.texts.size()
                                 + fp.models.size() + fp.skippedRecords);
            if (stated != read)
                lib.warnings.append(QStringLiteral("PcbLib: '%1': the Header states %2 records, "
                                                   "the reader walked %3")
                                        .arg(name)
                                        .arg(stated)
                                        .arg(read));
        }

        lib.footprints.push_back(std::move(fp));
        lib.stats.footprints += 1;
    }
}

} // namespace

// A growing bounding box over the footprint's own frame. An arc is sampled
// rather than covered by its whole circle: a 90-degree corner arc of a
// silkscreen frame would otherwise claim a quarter of a disc that is not drawn.
namespace {

struct Extent {
    bool first = true;
    Vec2d min, max;

    void add(const Vec2d& v)
    {
        if (first) {
            min = max = v;
            first = false;
            return;
        }
        min.x = std::min(min.x, v.x);
        min.y = std::min(min.y, v.y);
        max.x = std::max(max.x, v.x);
        max.y = std::max(max.y, v.y);
    }
    void addCircle(const Vec2d& c, double r)
    {
        add(Vec2d{c.x - r, c.y - r});
        add(Vec2d{c.x + r, c.y + r});
    }
    void addArc(const PcbLibArc& a)
    {
        const double sweep = a.endDeg - a.startDeg;
        if (std::abs(sweep) >= 359.999) {
            addCircle(a.center, a.radius);
            return;
        }
        const int steps = 16;
        for (int i = 0; i <= steps; ++i) {
            const double deg = a.startDeg + sweep * double(i) / double(steps);
            const double rad = deg * M_PI / 180.0;
            add(Vec2d{a.center.x + a.radius * std::cos(rad),
                      a.center.y + a.radius * std::sin(rad)});
        }
    }
};

void addDrawn(const PcbLibFootprint& fp, Extent& e, int onlyLayer)
{
    const auto wanted = [onlyLayer](int layer) { return onlyLayer < 0 || layer == onlyLayer; };
    for (const PcbLibTrack& t : fp.tracks)
        if (wanted(t.layer)) {
            e.add(t.start);
            e.add(t.end);
        }
    for (const PcbLibArc& a : fp.arcs)
        if (wanted(a.layer))
            e.addArc(a);
    for (const PcbLibFill& f : fp.fills)
        if (wanted(f.layer)) {
            e.add(f.corner1);
            e.add(f.corner2);
        }
    for (const PcbLibRegion& r : fp.regions)
        if (wanted(r.layer))
            for (const Vec2d& v : r.outline)
                e.add(v);
}

} // namespace

bool PcbLibFootprint::drawnBounds(Vec2d& min, Vec2d& max) const
{
    Extent e;
    for (const PcbLibPad& p : pads) {
        const double hx = std::abs(p.topSize.x) * 0.5;
        const double hy = std::abs(p.topSize.y) * 0.5;
        e.add(Vec2d{p.position.x - hx, p.position.y - hy});
        e.add(Vec2d{p.position.x + hx, p.position.y + hy});
    }
    addDrawn(*this, e, -1);
    if (e.first)
        return false;
    min = e.min;
    max = e.max;
    return true;
}

std::vector<PcbLibLayerExtent> PcbLibFootprint::layerExtents() const
{
    std::vector<int> layers;
    const auto note = [&layers](int layer) {
        if (std::find(layers.begin(), layers.end(), layer) == layers.end())
            layers.push_back(layer);
    };
    for (const PcbLibTrack& t : tracks)
        note(t.layer);
    for (const PcbLibArc& a : arcs)
        note(a.layer);
    for (const PcbLibFill& f : fills)
        note(f.layer);
    for (const PcbLibRegion& r : regions)
        note(r.layer);
    std::sort(layers.begin(), layers.end());

    std::vector<PcbLibLayerExtent> out;
    out.reserve(layers.size());
    for (const int layer : layers) {
        Extent e;
        addDrawn(*this, e, layer);
        if (e.first)
            continue;
        PcbLibLayerExtent le;
        le.layer = layer;
        le.min = e.min;
        le.max = e.max;
        for (const PcbLibTrack& t : tracks)
            if (t.layer == layer)
                le.items += 1;
        for (const PcbLibArc& a : arcs)
            if (a.layer == layer)
                le.items += 1;
        for (const PcbLibFill& f : fills)
            if (f.layer == layer)
                le.items += 1;
        for (const PcbLibRegion& r : regions)
            if (r.layer == layer)
                le.items += 1;
        out.push_back(le);
    }
    return out;
}

PcbLibCourtyard PcbLibFootprint::courtyardRect() const
{
    // WHICH LAYER. Mechanical 15 (code 71) is Altium's own template and the real
    // `LDL1117S50R_.IntLib` puts its courtyard there; UltraLibrarian draws the
    // BODY there and the COURTYARD on Mechanical 16 (code 72). The format states
    // no courtyard flag, so the discriminating question is the one a courtyard
    // exists to answer: does the rectangle CONTAIN the pads? A body never does
    // when its pads stick out (a QFP's pads reach ±11.476 mm, its body ±10.000).
    constexpr int kMechanical15 = 71;
    constexpr int kMechanical16 = 72;

    const auto extentOf = [this](int layer, Extent& e) {
        addDrawn(*this, e, layer);
        return !e.first;
    };
    Extent e15, e16;
    const bool has15 = extentOf(kMechanical15, e15);
    const bool has16 = extentOf(kMechanical16, e16);

    Vec2d padLo, padHi;
    const bool hasPads = padBounds(padLo, padHi);
    // No pads: there is nothing a rectangle could fail to contain, so the first
    // drawn candidate answers and the priority is the Altium default.
    const auto contains = [hasPads, &padLo, &padHi](const Extent& e) {
        if (!hasPads)
            return true;
        return padLo.x >= e.min.x && padHi.x <= e.max.x && padLo.y >= e.min.y
            && padHi.y <= e.max.y;
    };

    PcbLibCourtyard out;
    const auto take = [&out](int layer, const Extent& e, int rejected) {
        out.found = true;
        out.layer = layer;
        out.min = e.min;
        out.max = e.max;
        out.rejectedLayer = rejected;
        return out;
    };
    if (has15 && contains(e15))
        return take(kMechanical15, e15, 0);
    if (has16 && contains(e16))
        return take(kMechanical16, e16, has15 ? kMechanical15 : 0);
    // Neither rectangle contains the pads, or only one is drawn. The Altium
    // default is the one reported, so the containment control FAILS on it and
    // names a rectangle the vendor really drew, instead of on a layer we chose.
    if (has15)
        return take(kMechanical15, e15, 0);
    if (has16)
        return take(kMechanical16, e16, 0);
    return out;
}

bool PcbLibFootprint::courtyard(Vec2d& min, Vec2d& max) const
{
    const PcbLibCourtyard c = courtyardRect();
    if (!c.found)
        return false;
    min = c.min;
    max = c.max;
    return true;
}

int PcbLibFootprint::referenceLayer() const
{
    int top = 0;
    int bottom = 0;
    for (const PcbLibPad& p : pads) {
        if (p.layer == 1)
            top += 1;
        else if (p.layer == 32)
            bottom += 1;
    }
    // Through-hole pads state 74 (every copper layer) and vote for neither side:
    // a library footprint that is drawn bottom-side states 32 on its pads.
    return bottom > top ? 32 : 1;
}

bool PcbLibFootprint::padBounds(Vec2d& min, Vec2d& max) const
{
    if (pads.empty())
        return false;
    bool first = true;
    for (const PcbLibPad& p : pads) {
        const double hx = std::abs(p.topSize.x) * 0.5;
        const double hy = std::abs(p.topSize.y) * 0.5;
        const Vec2d corners[4] = {{p.position.x - hx, p.position.y - hy},
                                  {p.position.x + hx, p.position.y - hy},
                                  {p.position.x + hx, p.position.y + hy},
                                  {p.position.x - hx, p.position.y + hy}};
        for (const Vec2d& c : corners) {
            if (first) {
                min = max = c;
                first = false;
            } else {
                min.x = std::min(min.x, c.x);
                min.y = std::min(min.y, c.y);
                max.x = std::max(max.x, c.x);
                max.y = std::max(max.y, c.y);
            }
        }
    }
    return true;
}

QStringList PcbLibFootprint::padDescription() const
{
    QStringList out;
    out.reserve(int(pads.size()));
    for (const PcbLibPad& p : pads) {
        out.append(QStringLiteral("%1 %2x%3 @ %4,%5 L%6")
                       .arg(p.designator)
                       .arg(p.topSize.x, 0, 'f', 3)
                       .arg(p.topSize.y, 0, 'f', 3)
                       .arg(p.position.x, 0, 'f', 3)
                       .arg(p.position.y, 0, 'f', 3)
                       .arg(p.layer));
    }
    return out;
}

namespace {

// One number at a stated resolution. The value is rounded to that resolution
// FIRST, so a coordinate that came back as -1e-17 (the noise of a bridge that
// averaged two vertices) prints as 0.000000 and not as "-0.000000": at the
// format's own precision the two are the same place, and a digest that split
// them would refuse a round trip over a bit nobody can draw.
QString num(double v, int decimals)
{
    const double scale = std::pow(10.0, decimals);
    double rounded = std::round(v * scale) / scale;
    if (rounded == 0.0)
        rounded = 0.0; // -0.0 folds into +0.0
    return QString::number(rounded, 'f', decimals);
}

QString pt(const Vec2d& p) { return num(p.x, 6) + QLatin1Char(',') + num(p.y, 6); }

} // namespace

bool inflatePcbLibModelBody(const PcbLibModel& model, QByteArray& out, QString* error)
{
    if (!model.streamCompressed) {
        out = model.body;
        return true;
    }
    QByteArray plain;
    QString why;
    if (!inflateAt(model.body, 0, plain, why)) {
        if (error)
            *error = QStringLiteral("the 3D body '%1' does not inflate: %2").arg(model.name, why);
        return false;
    }
    out = plain;
    return true;
}

QStringList pcbLibFootprintDigestLines(const PcbLibFootprint& fp)
{
    // Lengths to 1 nm (6 decimals of a millimetre), angles to 1e-4 degree: the
    // resolution the format itself holds, so a value written to a file and read
    // back lands on the same string instead of on a different last bit.
    QStringList lines;
    lines.reserve(8 + int(fp.pads.size() + fp.tracks.size() + fp.arcs.size() + fp.fills.size()
                           + fp.regions.size() + fp.texts.size() + fp.models.size()));
    lines << QStringLiteral("pcblib-1");
    lines << QStringLiteral("name %1").arg(fp.name);
    lines << QStringLiteral("pattern %1").arg(fp.statedPattern);
    lines << QStringLiteral("description %1").arg(fp.description);
    lines << QStringLiteral("height %1").arg(num(fp.heightMm, 6));
    lines << QStringLiteral("anchor %1").arg(pt(fp.anchor));
    lines << QStringLiteral("skipped %1").arg(fp.skippedRecords);

    for (const PcbLibPad& p : fp.pads) {
        lines << QStringLiteral("pad %1 L%2 at %3 %4/%5/%6 hole %7 shape %8 rot %9 plated %10 "
                                "mode %11 paste %12 m%13 solder %14 m%15 holerot %16 to %17 "
                                "from %18")
                     .arg(p.designator)
                     .arg(p.layer)
                     .arg(pt(p.position), pt(p.topSize), pt(p.midSize), pt(p.botSize))
                     .arg(num(p.holeSize, 6))
                     .arg(p.shape)
                     .arg(num(p.rotationDeg, 4))
                     .arg(p.plated ? 1 : 0)
                     .arg(p.padMode)
                     .arg(num(p.pasteExpansion, 6))
                     .arg(p.pasteMode)
                     .arg(num(p.solderExpansion, 6))
                     .arg(p.solderMode)
                     .arg(num(p.holeRotationDeg, 4))
                     .arg(p.toLayer)
                     .arg(p.fromLayer);
    }
    for (const PcbLibTrack& t : fp.tracks)
        lines << QStringLiteral("track L%1 %2 -> %3 w %4")
                     .arg(t.layer)
                     .arg(pt(t.start), pt(t.end), num(t.width, 6));
    for (const PcbLibArc& a : fp.arcs)
        lines << QStringLiteral("arc L%1 c %2 r %3 %4..%5 w %6")
                     .arg(a.layer)
                     .arg(pt(a.center))
                     .arg(num(a.radius, 6))
                     .arg(num(a.startDeg, 4), num(a.endDeg, 4), num(a.width, 6));
    for (const PcbLibFill& f : fp.fills)
        lines << QStringLiteral("fill L%1 %2 %3 rot %4")
                     .arg(f.layer)
                     .arg(pt(f.corner1), pt(f.corner2), num(f.rotationDeg, 4));
    for (const PcbLibRegion& r : fp.regions) {
        QString ring;
        for (const Vec2d& v : r.outline)
            ring += pt(v) + QLatin1Char(';');
        lines << QStringLiteral("region L%1 holes %2 ring %3").arg(r.layer).arg(r.holes).arg(ring);
    }
    for (const PcbLibText& t : fp.texts)
        lines << QStringLiteral("text L%1 at %2 h %3 rot %4 '%5'")
                     .arg(t.layer)
                     .arg(pt(t.position), num(t.height, 6), num(t.rotationDeg, 4), t.text);
    for (const PcbLibModel& m : fp.models) {
        const QString body =
            m.body.isEmpty()
                ? QStringLiteral("none")
                : QString::fromLatin1(
                      QCryptographicHash::hash(m.body, QCryptographicHash::Sha256).toHex());
        lines << QStringLiteral("model %1 id %2 embed %3 sum %4 2d %5 rot2d %6 3d %7/%8/%9 dz %10 "
                                "type %11 stream %12 %13 bytes %14 compressed %15 body %16")
                     .arg(m.name, m.id)
                     .arg(m.embedded ? 1 : 0)
                     .arg(m.checksum)
                     .arg(pt(m.offset2d))
                     .arg(num(m.rotation2d, 4))
                     .arg(num(m.rotX, 4), num(m.rotY, 4), num(m.rotZ, 4))
                     .arg(num(m.dz, 6))
                     .arg(m.modelType)
                     .arg(m.streamPath)
                     .arg(m.streamBytes)
                     .arg(m.streamCompressed ? 1 : 0)
                     .arg(body);
    }

    return lines;
}

QString pcbLibFootprintDigest(const PcbLibFootprint& fp)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(pcbLibFootprintDigestLines(fp).join(QLatin1Char('\n')).toUtf8());
    return QString::fromLatin1(hash.result().toHex());
}

const PcbLibFootprint* PcbLibLibrary::find(const QString& name) const
{
    for (const PcbLibFootprint& fp : footprints)
        if (fp.name.compare(name, Qt::CaseInsensitive) == 0)
            return &fp;
    for (const PcbLibFootprint& fp : footprints)
        if (fp.statedPattern.compare(name, Qt::CaseInsensitive) == 0)
            return &fp;
    return nullptr;
}

QStringList PcbLibLibrary::names() const
{
    QStringList out;
    out.reserve(int(footprints.size()));
    for (const PcbLibFootprint& fp : footprints)
        out.append(fp.name);
    return out;
}

PcbLibLibrary readPcbLibBytes(const QByteArray& bytes, const QString& pathForMessages)
{
    PcbLibLibrary lib;
    lib.path = pathForMessages;

    if (bytes.isEmpty()) {
        lib.error = QStringLiteral("%1 is empty").arg(pathForMessages);
        return lib;
    }
    if (!altium::Cfb::looksLike(bytes)) {
        lib.error = QStringLiteral("%1 is not an OLE2 compound document").arg(pathForMessages);
        return lib;
    }
    altium::Cfb outer;
    QString error;
    if (!outer.open(bytes, error)) {
        lib.error = QStringLiteral("%1: %2").arg(pathForMessages, error);
        return lib;
    }

    // .IntLib: PCBLib/<n>.pcblib streams, each one prefix byte + zlib.
    QStringList inner;
    for (const QString& path : outer.paths()) {
        const QStringList parts = path.split(QLatin1Char('/'));
        if (parts.size() == 2 && parts.at(0) == QLatin1String("PCBLib")
            && parts.at(1).endsWith(QLatin1String(".pcblib"), Qt::CaseInsensitive))
            inner.append(path);
    }

    if (!inner.isEmpty()) {
        for (const QString& path : inner) {
            const QByteArray packed = outer.stream(path);
            QByteArray plain;
            QString why;
            int usedSkip = 0;
            if (!inflateStream(packed, plain, why, usedSkip)) {
                lib.warnings.append(QStringLiteral("%1: %2 — that stream is skipped")
                                        .arg(path, why));
                continue;
            }
            lib.stats.inflatedStreams += 1;
            lib.stats.compressedBytes += int(packed.size());
            lib.stats.inflatedBytes += int(plain.size());
            if (usedSkip != 1)
                lib.warnings.append(QStringLiteral("%1: the zlib payload starts at offset %2 "
                                                   "(measured prefix byte count)")
                                        .arg(path)
                                        .arg(usedSkip));
            altium::Cfb cfb;
            QString innerError;
            if (!cfb.open(plain, innerError)) {
                lib.warnings.append(QStringLiteral("%1: inflated to %2 bytes that are not an "
                                                   "MS-CFB container: %3")
                                        .arg(path)
                                        .arg(plain.size())
                                        .arg(innerError));
                continue;
            }
            readLibraryContainer(cfb, lib);
        }
        lib.ok = !lib.footprints.empty();
        if (!lib.ok && lib.error.isEmpty())
            lib.error = QStringLiteral("%1: no footprint could be read from its PCBLib streams")
                            .arg(pathForMessages);
        return lib;
    }

    // .PcbLib: the container IS the library.
    const QByteArray header = outer.stream(QStringLiteral("FileHeader"));
    const bool isLibrary = header.contains("PCB 6.0 Binary Library File")
                           || header.contains("PCB Library")
                           || hasUtf16LibraryMarker(header);
    if (!isLibrary) {
        if (outer.contains(QStringLiteral("Nets6/Data"))
            || outer.contains(QStringLiteral("Pads6/Data")))
            lib.error = QStringLiteral("%1 is an Altium BOARD (.PcbDoc), not a footprint library")
                            .arg(pathForMessages);
        else if (outer.contains(QStringLiteral("FileHeader")))
            lib.error = QStringLiteral("%1 carries an Altium header this reader does not know "
                                       "as a footprint library")
                            .arg(pathForMessages);
        else
            lib.error = QStringLiteral("%1 is an OLE2 document with no Altium library header")
                            .arg(pathForMessages);
        return lib;
    }

    readLibraryContainer(outer, lib);
    lib.ok = !lib.footprints.empty();
    if (!lib.ok && lib.error.isEmpty())
        lib.error = QStringLiteral("%1 holds no footprint").arg(pathForMessages);
    return lib;
}

PcbLibLibrary readPcbLib(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        PcbLibLibrary lib;
        lib.path = path;
        lib.error = QStringLiteral("cannot read %1: %2").arg(path, f.errorString());
        return lib;
    }
    return readPcbLibBytes(f.readAll(), path);
}

bool looksLikePcbLib(const QString& path)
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
    // A .PcbDoc is refused by the same rule it refuses a .PcbLib.
    if (cfb.contains(QStringLiteral("Nets6/Data")) || cfb.contains(QStringLiteral("Pads6/Data")))
        return false;
    for (const QString& p : cfb.paths()) {
        const QStringList parts = p.split(QLatin1Char('/'));
        if (parts.size() == 2 && parts.at(0) == QLatin1String("PCBLib")
            && parts.at(1).endsWith(QLatin1String(".pcblib"), Qt::CaseInsensitive))
            return true;
    }
    const QByteArray header = cfb.stream(QStringLiteral("FileHeader"));
    if (!header.contains("PCB 6.0 Binary Library File") && !header.contains("PCB Library")
        && !hasUtf16LibraryMarker(header))
        return false;
    return !footprintStorages(cfb).isEmpty();
}

} // namespace viki
