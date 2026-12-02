#include "io/altium/PcbLibWriter.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QVector>

#include "doc/Annotations.h"
#include "doc/EntitiesEx.h"
#include "io/altium/CfbWriter.h"
#include "pcb/FootprintLib.h"
#include "pcb/PadStack.h"

// See io/altium/PcbLibWriter.h for the contract. The offsets below are the ones
// io/altium/PcbLibIo.cpp DECODES, which is what makes this writer its inverse:
// every number is placed where the reader looks for it, and nothing else is
// placed at all. Where the reader states a record's length (a 45-byte arc, a
// 33-byte track), that is the length written — a longer record would be bytes
// this writer cannot justify.
namespace viki {
namespace {

constexpr double kUnitMm = 0.0254 * 1e-4; // 1/10 000 mil, Altium's integer unit
constexpr int kMaxStorageName = 31;       // characters an MS-CFB directory name holds
constexpr int kMechanical13 = 69;         // the layer Altium puts a 3D body on
constexpr int kRecordFootprintName = 0x11;// the leading record of `<name>/Data`
constexpr int kFlagsByte = 0x0c;          // byte 1 of every record header, as measured

// ------------------------------------------------------------------ encoding
void putU8(QByteArray& d, int o, int v) { d[o] = char(v & 0xFF); }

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

void putI32(QByteArray& d, int o, qint32 v) { putU32(d, o, quint32(v)); }

void putF64(QByteArray& d, int o, double v) { std::memcpy(d.data() + o, &v, 8); }

void appendU32(QByteArray& d, quint32 v)
{
    for (int i = 0; i < 4; ++i)
        d.append(char((v >> (8 * i)) & 0xFF));
}

// A length-prefixed sub-record: u32 length, then the bytes. The framing every
// Altium binary record uses, and the one the reader's `takeSub` walks.
void appendSub(QByteArray& rec, const QByteArray& sub)
{
    appendU32(rec, quint32(sub.size()));
    rec += sub;
}

// The frame of a property record (`Parameters`, `Library/Data`,
// `Library/Models/Data`): u32 length, then the ASCII text.
QByteArray propRecord(const QString& text)
{
    const QByteArray body = text.toLatin1();
    QByteArray out;
    appendU32(out, quint32(body.size()));
    out += body;
    return out;
}

QByteArray lengthRecord(quint32 v)
{
    QByteArray out;
    appendU32(out, v);
    return out;
}

qint32 unitsOf(double mm) { return qint32(std::llround(mm / kUnitMm)); }

// The 13-byte header every binary record starts with: the layer, a flags byte
// the reader does not decode (0x0c on every record of the measured library), a
// zero, then five 0xFFFF "none" indices (net, polygon, component, …) — the
// shape measured on the reference library for pad, track, arc and body records.
QByteArray recordHeader(int layer)
{
    QByteArray h(13, '\0');
    putU8(h, 0, layer);
    putU8(h, 1, kFlagsByte);
    putU8(h, 2, 0);
    for (const int o : {3, 5, 7, 9, 11})
        putU16(h, o, 0xFFFF);
    return h;
}

// A zero-filled record body of `size` bytes carrying the common header. The
// bytes the reader does not decode are ZERO, not invented values.
QByteArray recordBytes(int layer, int size)
{
    QByteArray s(size, '\0');
    const QByteArray h = recordHeader(layer);
    std::memcpy(s.data(), h.constData(), size_t(std::min(int(h.size()), size)));
    return s;
}

QString milText(double mm)
{
    const double v = mm == 0.0 ? 0.0 : mm / 0.0254;
    return QString::number(v, 'f', 6) + QStringLiteral("mil");
}

bool latin1Only(const QString& s)
{
    for (const QChar c : s)
        if (c.unicode() > 0xFF)
            return false;
    return true;
}

// A string that goes into a `|KEY=VALUE|` property block must not carry the
// frame's own separator.
bool propSafe(const QString& s) { return !s.contains(QLatin1Char('|')); }

// -------------------------------------------------------------- the records
QByteArray arcRecord(const PcbLibArc& a)
{
    QByteArray s = recordBytes(a.layer, 45);
    putI32(s, 13, unitsOf(a.center.x));
    putI32(s, 17, unitsOf(a.center.y));
    putU32(s, 21, quint32(std::llround(a.radius / kUnitMm)));
    putF64(s, 25, a.startDeg);
    putF64(s, 33, a.endDeg);
    putU32(s, 41, quint32(std::llround(a.width / kUnitMm)));

    QByteArray rec;
    rec.append(char(1));
    appendSub(rec, s);
    return rec;
}

// The pad's drawn sub-record. 110 bytes is the short form the fixture writes and
// the reader decodes through `solderMode`; the 120-byte form adds the hole
// rotation (offset 110) and the layer range (114 / 117). Which one a pad needs
// is decided by what it STATES: a pad with neither is written short, so the read
// back answers exactly what was written.
QByteArray padSub5(const PcbLibPad& p, bool longForm)
{
    QByteArray s(longForm ? 120 : 110, '\0');
    putU8(s, 0, p.layer);
    putU8(s, 1, kFlagsByte);
    putU8(s, 2, 0);
    for (const int o : {3, 5, 7, 9, 11})
        putU16(s, o, 0xFFFF);
    putI32(s, 13, unitsOf(p.position.x));
    putI32(s, 17, unitsOf(p.position.y));
    putI32(s, 21, unitsOf(p.topSize.x));
    putI32(s, 25, unitsOf(p.topSize.y));
    putI32(s, 29, unitsOf(p.midSize.x));
    putI32(s, 33, unitsOf(p.midSize.y));
    putI32(s, 37, unitsOf(p.botSize.x));
    putI32(s, 41, unitsOf(p.botSize.y));
    putU32(s, 45, quint32(std::llround(p.holeSize / kUnitMm)));
    putU8(s, 49, p.shape);
    putU8(s, 50, p.shape);
    putU8(s, 51, p.shape);
    putF64(s, 52, p.rotationDeg);
    putU8(s, 60, p.plated ? 1 : 0);
    putU8(s, 62, p.padMode);
    putI32(s, 86, unitsOf(p.pasteExpansion));
    putI32(s, 90, unitsOf(p.solderExpansion));
    putU8(s, 101, p.pasteMode);
    putU8(s, 102, p.solderMode);
    if (longForm) {
        // The reader takes the hole rotation as the eight bytes at 110 and the
        // layer range as the bytes at 114 and 117 — i.e. the range's bytes ARE
        // part of that double. Writing the double first and the two bytes after
        // it reproduces the eight bytes exactly when the values came from a
        // file, which is the only way this pair can be inverted.
        putF64(s, 110, p.holeRotationDeg);
        putU8(s, 114, p.toLayer);
        putU8(s, 117, p.fromLayer);
    }
    return s;
}

QByteArray padRecord(const PcbLibPad& p)
{
    const bool longForm = p.toLayer >= 0 || p.fromLayer >= 0 || p.holeRotationDeg != 0.0;

    QByteArray des = p.designator.toLatin1();
    QByteArray name;
    name.append(char(des.size()));
    name += des;

    QByteArray rec;
    rec.append(char(2));
    appendSub(rec, name);         // sub-record 1: the designator
    appendSub(rec, QByteArray()); // 2, 3 and 4: not stated by the read result
    appendSub(rec, QByteArray());
    appendSub(rec, QByteArray());
    appendSub(rec, padSub5(p, longForm)); // 5: the drawn geometry
    appendSub(rec, QByteArray());         // 6: the per-layer table, not stated
    return rec;
}

QByteArray trackRecord(const PcbLibTrack& t)
{
    QByteArray s = recordBytes(t.layer, 33);
    putI32(s, 13, unitsOf(t.start.x));
    putI32(s, 17, unitsOf(t.start.y));
    putI32(s, 21, unitsOf(t.end.x));
    putI32(s, 25, unitsOf(t.end.y));
    putU32(s, 29, quint32(std::llround(t.width / kUnitMm)));

    QByteArray rec;
    rec.append(char(4));
    appendSub(rec, s);
    return rec;
}

QByteArray textRecord(const PcbLibText& t)
{
    QByteArray s = recordBytes(t.layer, 35);
    putI32(s, 13, unitsOf(t.position.x));
    putI32(s, 17, unitsOf(t.position.y));
    putI32(s, 21, unitsOf(std::abs(t.height)));
    putF64(s, 27, t.rotationDeg);

    QByteArray body;
    const QByteArray text = t.text.toLatin1();
    body.append(char(text.size()));
    body += text;

    QByteArray rec;
    rec.append(char(5));
    appendSub(rec, s);
    appendSub(rec, body);
    return rec;
}

QByteArray fillRecord(const PcbLibFill& f)
{
    QByteArray s = recordBytes(f.layer, 37);
    putI32(s, 13, unitsOf(f.corner1.x));
    putI32(s, 17, unitsOf(f.corner1.y));
    putI32(s, 21, unitsOf(f.corner2.x));
    putI32(s, 25, unitsOf(f.corner2.y));
    putF64(s, 29, f.rotationDeg);

    QByteArray rec;
    rec.append(char(6));
    appendSub(rec, s);
    return rec;
}

QByteArray regionRecord(const PcbLibRegion& r)
{
    QByteArray s = recordBytes(r.layer, 22);
    putU16(s, 14, quint16(r.holes)); // 0: a region with holes is refused earlier
    putU32(s, 18, 0);                // no property block: nothing to state
    appendU32(s, quint32(r.outline.size()));
    for (const Vec2d& v : r.outline) {
        // The region's vertices are DOUBLES of Altium units, not integers: the
        // reader multiplies them by the unit, so that is what is written.
        double x = double(unitsOf(v.x));
        double y = double(unitsOf(v.y));
        s.append(reinterpret_cast<const char*>(&x), 8);
        s.append(reinterpret_cast<const char*>(&y), 8);
    }

    QByteArray rec;
    rec.append(char(11));
    appendSub(rec, s);
    return rec;
}

QString modelProperties(const PcbLibModel& m)
{
    QString p = QStringLiteral("|MODELID=%1|MODEL.CHECKSUM=%2|MODEL.EMBED=%3|MODEL.NAME=%4")
                    .arg(m.id)
                    .arg(m.checksum)
                    .arg(m.embedded ? QStringLiteral("TRUE") : QStringLiteral("FALSE"), m.name);
    p += QStringLiteral("|MODEL.2D.X=%1|MODEL.2D.Y=%2|MODEL.2D.ROTATION=%3")
             .arg(milText(m.offset2d.x), milText(m.offset2d.y))
             .arg(m.rotation2d, 0, 'f', 3);
    p += QStringLiteral("|MODEL.3D.ROTX=%1|MODEL.3D.ROTY=%2|MODEL.3D.ROTZ=%3")
             .arg(m.rotX, 0, 'f', 3)
             .arg(m.rotY, 0, 'f', 3)
             .arg(m.rotZ, 0, 'f', 3);
    p += QStringLiteral("|MODEL.3D.DZ=%1|MODEL.MODELTYPE=%2|").arg(milText(m.dz)).arg(m.modelType);
    return p;
}

QByteArray modelRecord(const PcbLibModel& m)
{
    const QByteArray props = modelProperties(m).toLatin1();
    QByteArray s = recordBytes(kMechanical13, 22);
    putU32(s, 18, quint32(props.size()));
    s += props;

    QByteArray rec;
    rec.append(char(12));
    appendSub(rec, s);
    return rec;
}

// The library-level model table: one property record per model, measured shape.
QString modelTableRecord(const PcbLibModel& m)
{
    return QStringLiteral("|EMBED=%1|MODELSOURCE=Undefined|ID=%2|ROTX=%3|ROTY=%4|ROTZ=%5|DZ=%6"
                          "|CHECKSUM=%7|NAME=%8|")
        .arg(m.embedded ? QStringLiteral("TRUE") : QStringLiteral("FALSE"), m.id)
        .arg(m.rotX, 0, 'f', 3)
        .arg(m.rotY, 0, 'f', 3)
        .arg(m.rotZ, 0, 'f', 3)
        .arg(m.dz, 0, 'f', 6)
        .arg(m.checksum)
        .arg(m.name);
}

// --------------------------------------------------------------------- pads
// The Altium shape code of a document pad. The reader's rule is
// pcb::padShapeFromAltium (one definition, PadStack.h); this is its inverse:
// circle AND oval are both code 1 (the two sides tell them apart), rect is 2,
// octagon is 3.
int altiumShapeCode(pcb::PadShape s)
{
    switch (s) {
    case pcb::PadShape::Rect:
        return 2;
    case pcb::PadShape::Octagon:
        return 3;
    case pcb::PadShape::Circle:
    case pcb::PadShape::Oval:
        return 1;
    }
    return 2;
}

// --------------------------------------------------------------- validation
// Everything a footprint states that this writer cannot put in a file, named.
// The first failure stops the whole write: a library is all or nothing.
bool validateFootprint(const PcbLibFootprint& fp, QString& error)
{
    const QString where = QStringLiteral("footprint '%1'").arg(fp.name);
    if (fp.name.trimmed().isEmpty()) {
        error = QStringLiteral("a footprint states no name");
        return false;
    }
    if (fp.name.size() > kMaxStorageName) {
        error = QStringLiteral("%1: the name is %2 characters, the container holds %3")
                    .arg(where)
                    .arg(fp.name.size())
                    .arg(kMaxStorageName);
        return false;
    }
    if (fp.name.contains(QLatin1Char('/')) || !propSafe(fp.name)) {
        error = QStringLiteral("%1: the name carries '/' or the property frame's separator")
                    .arg(where);
        return false;
    }
    if (!latin1Only(fp.name)) {
        error = QStringLiteral("%1: the name is not Latin-1, and the record states it in Latin-1 "
                               "while the directory states it in UTF-16 — the two would disagree")
                    .arg(where);
        return false;
    }
    if (!propSafe(fp.description) || !latin1Only(fp.description)) {
        error = QStringLiteral("%1: the description is not Latin-1 or carries the property "
                               "frame's separator").arg(where);
        return false;
    }
    if (fp.anchor.x != 0.0 || fp.anchor.y != 0.0) {
        // The format has no anchor field: a library's origin IS the frame every
        // primitive is stated in. A footprint whose anchor is elsewhere would
        // move when written, so it is refused instead of silently re-based.
        error = QStringLiteral("%1: the anchor is (%2,%3) and a library states no anchor — the "
                               "origin is the frame, so this footprint would move")
                    .arg(where)
                    .arg(fp.anchor.x, 0, 'f', 4)
                    .arg(fp.anchor.y, 0, 'f', 4);
        return false;
    }
    if (!std::isfinite(fp.heightMm) || fp.heightMm < 0.0) {
        error = QStringLiteral("%1: the height (%2) is not a length").arg(where).arg(fp.heightMm);
        return false;
    }

    for (const PcbLibPad& p : fp.pads) {
        if (p.designator.trimmed().isEmpty()) {
            error = QStringLiteral("%1: a pad states no designator (the reader would name it "
                                   "'(unnumbered)', so the file would not read back as written)")
                        .arg(where);
            return false;
        }
        if (p.designator.size() > 255 || !latin1Only(p.designator)) {
            error = QStringLiteral("%1: pad '%2' has a designator the record cannot hold "
                                   "(1..255 Latin-1 characters)")
                        .arg(where, p.designator);
            return false;
        }
        if (!(p.topSize.x > 0.0) || !(p.topSize.y > 0.0)) {
            error = QStringLiteral("%1: pad '%2' states no drawn size").arg(where, p.designator);
            return false;
        }
        if (p.holeRotationDeg != 0.0 && (p.toLayer < 0 || p.fromLayer < 0)) {
            // The reader takes the hole rotation from the eight bytes at 110 and
            // the layer range from bytes 114/117 — inside that double. One cannot
            // be written without the other: a pad that states a rotation and no
            // range has no faithful record, so it is refused rather than rounded.
            error = QStringLiteral("%1: pad '%2' states a hole rotation but no layer range; the "
                                   "reader's two fields share the same eight bytes, so this pad "
                                   "cannot be written faithfully")
                        .arg(where, p.designator);
            return false;
        }
        if (p.layer < 0 || p.layer > 255 || p.toLayer > 255 || p.fromLayer > 255) {
            error = QStringLiteral("%1: pad '%2' states a layer out of range")
                        .arg(where, p.designator);
            return false;
        }
        const double nums[] = {p.position.x, p.position.y,     p.topSize.x,     p.topSize.y,
                               p.midSize.x,  p.midSize.y,      p.botSize.x,     p.botSize.y,
                               p.holeSize,   p.rotationDeg,    p.pasteExpansion, p.solderExpansion,
                               p.holeRotationDeg};
        for (const double v : nums)
            if (!std::isfinite(v)) {
                error = QStringLiteral("%1: pad '%2' states a number that is not finite")
                            .arg(where, p.designator);
                return false;
            }
    }
    for (const PcbLibArc& a : fp.arcs) {
        if (!(a.radius > 0.0) || !std::isfinite(a.startDeg) || !std::isfinite(a.endDeg)
            || !std::isfinite(a.width) || !std::isfinite(a.center.x)
            || !std::isfinite(a.center.y)) {
            error = QStringLiteral("%1: an arc states no radius or a number that is not finite")
                        .arg(where);
            return false;
        }
    }
    for (const PcbLibTrack& t : fp.tracks)
        if (!std::isfinite(t.width) || !std::isfinite(t.start.x) || !std::isfinite(t.start.y)
            || !std::isfinite(t.end.x) || !std::isfinite(t.end.y)) {
            error = QStringLiteral("%1: a track states a number that is not finite").arg(where);
            return false;
        }
    for (const PcbLibFill& f : fp.fills)
        if (!std::isfinite(f.rotationDeg) || !std::isfinite(f.corner1.x)
            || !std::isfinite(f.corner1.y) || !std::isfinite(f.corner2.x)
            || !std::isfinite(f.corner2.y)) {
            error = QStringLiteral("%1: a fill states a number that is not finite").arg(where);
            return false;
        }
    for (const PcbLibRegion& r : fp.regions) {
        if (r.holes > 0) {
            error = QStringLiteral("%1: a region on layer %2 states %3 hole(s), and the read "
                                   "result carries their COUNT but not their rings — writing the "
                                   "outline alone would claim a solid region")
                        .arg(where)
                        .arg(r.layer)
                        .arg(r.holes);
            return false;
        }
        if (r.outline.size() < 3) {
            error = QStringLiteral("%1: a region on layer %2 has %3 vertices (at least 3 needed)")
                        .arg(where)
                        .arg(r.layer)
                        .arg(int(r.outline.size()));
            return false;
        }
    }
    for (const PcbLibText& t : fp.texts) {
        if (t.text.isEmpty()) {
            error = QStringLiteral("%1: a text states no string (the reader drops it, so the file "
                                   "would not read back as written)").arg(where);
            return false;
        }
        if (t.text.size() > 255 || !latin1Only(t.text) || !(t.height > 0.0)) {
            error = QStringLiteral("%1: the text '%2' is not 1..255 Latin-1 characters at a "
                                   "positive height").arg(where, t.text);
            return false;
        }
    }
    for (const PcbLibModel& m : fp.models) {
        if (!propSafe(m.name) || !propSafe(m.id) || !latin1Only(m.name) || !latin1Only(m.id)) {
            error = QStringLiteral("%1: a 3D body's name or GUID carries the property frame's "
                                   "separator or is not Latin-1").arg(where);
            return false;
        }
        if (m.embedded && m.body.isEmpty()) {
            error = QStringLiteral("%1: the 3D body '%2' states EMBED but the read result carries "
                                   "no bytes — the reference is writable, a body that is not "
                                   "there is not").arg(where, m.name.isEmpty() ? m.id : m.name);
            return false;
        }
    }
    if (fp.pads.empty() && fp.tracks.empty() && fp.arcs.empty() && fp.fills.empty()
        && fp.regions.empty() && fp.texts.empty() && fp.models.empty()) {
        error = QStringLiteral("%1 states nothing a library could carry").arg(where);
        return false;
    }
    return true;
}

} // namespace

bool writePcbLibBytes(const std::vector<PcbLibFootprint>& footprints, QByteArray& out,
                      QString& error, QStringList* named)
{
    QStringList notes;
    const auto fail = [&](const QString& why) {
        error = why;
        if (named)
            *named = notes;
        return false;
    };

    if (footprints.empty())
        return fail(QStringLiteral("no footprint to write: a library is at least one pattern"));

    // THE LIBRARY'S ORDER IS THE CONTAINER'S ORDER. A reader gets the footprints
    // back in directory order (shorter name first, then the upper-cased name), so
    // writing them in that same order is what makes write(read(file)) == file —
    // and what makes two calls with the same footprints produce the same bytes
    // whatever order the caller listed them in.
    std::vector<PcbLibFootprint> ordered = footprints;
    std::stable_sort(ordered.begin(), ordered.end(),
                     [](const PcbLibFootprint& a, const PcbLibFootprint& b) {
                         return altium::cfbNameCompare(a.name, b.name) < 0;
                     });

    QSet<QString> seen;
    int embeddedBodies = 0;
    for (const PcbLibFootprint& fp : ordered) {
        QString why;
        if (!validateFootprint(fp, why))
            return fail(why);
        const QString key = fp.name.toUpper();
        if (seen.contains(key))
            return fail(QStringLiteral("two footprints are named '%1': a library's storages are "
                                       "unique case-insensitively").arg(fp.name));
        seen.insert(key);
        for (const PcbLibModel& m : fp.models)
            if (m.embedded)
                ++embeddedBodies;
    }
    if (embeddedBodies > 1) {
        // The reader addresses a body as `Library/Models/<index in the footprint>`,
        // so two bodies in one library would both have to live at the same path.
        return fail(QStringLiteral("%1 3D bodies are marked EMBED: this reader addresses a body's "
                                   "stream by its index in the footprint, so a library can carry "
                                   "one embedded body and no more").arg(embeddedBodies));
    }

    std::vector<altium::CfbStreamBytes> streams;
    streams.push_back({QStringLiteral("FileHeader"),
                       QByteArray("PCB 6.0 Binary Library File")});
    streams.push_back({QStringLiteral("Library/Header"), lengthRecord(1)});
    streams.push_back(
        {QStringLiteral("Library/Data"),
         propRecord(QStringLiteral("|KIND=Protel_Advanced_PCB_Library|VERSION=3.00|"
                                   "V9_MASTERSTACK_NAME=Master layer stack|"))});
    streams.push_back({QStringLiteral("Library/EmbeddedFonts"), QByteArray(4, '\0')});

    QByteArray modelTable;
    int modelRecords = 0;
    int bodyIndex = -1;
    QByteArray body;

    for (const PcbLibFootprint& fp : ordered) {
        QByteArray data;
        QByteArray nameRec;
        nameRec.append(char(kRecordFootprintName));
        nameRec += fp.name.toLatin1();
        appendSub(data, nameRec);

        for (const PcbLibPad& p : fp.pads)
            data += padRecord(p);
        for (const PcbLibTrack& t : fp.tracks)
            data += trackRecord(t);
        for (const PcbLibArc& a : fp.arcs)
            data += arcRecord(a);
        for (const PcbLibFill& f : fp.fills)
            data += fillRecord(f);
        for (const PcbLibRegion& r : fp.regions)
            data += regionRecord(r);
        for (const PcbLibText& t : fp.texts)
            data += textRecord(t);
        for (int k = 0; k < int(fp.models.size()); ++k) {
            const PcbLibModel& m = fp.models[size_t(k)];
            data += modelRecord(m);
            appendSub(modelTable, modelTableRecord(m).toLatin1());
            ++modelRecords;
            if (m.embedded) {
                bodyIndex = k;
                body = m.body;
            }
        }

        const int recordCount = int(fp.pads.size() + fp.tracks.size() + fp.arcs.size()
                                    + fp.fills.size() + fp.regions.size() + fp.texts.size()
                                    + fp.models.size());

        const QString params =
            QStringLiteral("|PATTERN=%1|HEIGHT=%2|DESCRIPTION=%3|")
                .arg(fp.statedPattern.isEmpty() ? fp.name : fp.statedPattern,
                     milText(fp.heightMm), fp.description);

        streams.push_back(
            {fp.name + QStringLiteral("/Header"), lengthRecord(quint32(recordCount))});
        streams.push_back({fp.name + QStringLiteral("/Data"), data});
        streams.push_back({fp.name + QStringLiteral("/Parameters"), propRecord(params)});
    }

    if (modelRecords > 0) {
        streams.push_back({QStringLiteral("Library/Models/Header"),
                           lengthRecord(quint32(modelRecords))});
        streams.push_back({QStringLiteral("Library/Models/Data"), modelTable});
    }
    if (bodyIndex >= 0)
        streams.push_back({QStringLiteral("Library/Models/%1").arg(bodyIndex), body});

    notes << QStringLiteral("library layer stack: only KIND/VERSION/MASTERSTACK_NAME are written "
                            "— the V9_MASTERSTACK_* / V9_STACK_* keys a real Library/Data carries "
                            "are not modelled by the reader");
    if (embeddedBodies == 1)
        notes << QStringLiteral("the embedded 3D body is carried VERBATIM as "
                                "Library/Models/%1").arg(bodyIndex);

    QByteArray bytes;
    QString cfbError;
    if (!altium::writeCfb(streams, bytes, cfbError))
        return fail(QStringLiteral("the container could not be built: %1").arg(cfbError));

    out = bytes;
    if (named)
        *named = notes;
    return true;
}

PcbLibWriteReport writePcbLibFile(const QString& path, const std::vector<PcbLibFootprint>& footprints)
{
    PcbLibWriteReport report;
    report.path = path;

    QByteArray bytes;
    QString error;
    if (!writePcbLibBytes(footprints, bytes, error, &report.named)) {
        report.error = error;
        return report;
    }

    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        report.error = QStringLiteral("cannot write %1: %2").arg(path, file.errorString());
        return report;
    }
    const qint64 written = file.write(bytes);
    file.close();
    if (written != qint64(bytes.size())) {
        QFile::remove(path);
        report.error = QStringLiteral("%1: %2 of %3 bytes written")
                           .arg(path)
                           .arg(written)
                           .arg(bytes.size());
        return report;
    }
    report.bytes = bytes.size();
    report.sha256 = QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());

    // THE FILE READS BACK, or it is not written: a library this writer produces
    // and its own reader cannot open is not a deliverable.
    const PcbLibLibrary back = readPcbLibBytes(bytes, path);
    if (!back.ok) {
        QFile::remove(path);
        report.error = QStringLiteral("the file does not read back: %1").arg(back.error);
        return report;
    }

    QStringList digests;
    for (const PcbLibFootprint& fp : back.footprints) {
        digests << pcbLibFootprintDigest(fp);
        report.pads += int(fp.pads.size());
        report.tracks += int(fp.tracks.size());
        report.arcs += int(fp.arcs.size());
        report.fills += int(fp.fills.size());
        report.regions += int(fp.regions.size());
        report.texts += int(fp.texts.size());
        report.models += int(fp.models.size());
    }
    report.footprints = int(back.footprints.size());
    report.digest = digests.join(QLatin1Char(' '));

    // THE FIXED POINT: writing what was READ must reproduce the same bytes. That
    // is what makes the file a function of the read result and not of the
    // caller's floating-point spelling.
    QByteArray again;
    QString againError;
    if (!writePcbLibBytes(back.footprints, again, againError, nullptr) || again != bytes) {
        QFile::remove(path);
        report.error = QStringLiteral("the file is not a fixed point of the writer: re-reading it "
                                      "and writing it again changes the bytes (%1)")
                           .arg(againError.isEmpty() ? QStringLiteral("same count, other bytes")
                                                     : againError);
        return report;
    }
    report.verified = true;
    report.ok = true;
    return report;
}

std::vector<PcbLibWriteReport> writePcbLibDirectory(const QString& dir,
                                                    const std::vector<PcbLibFootprint>& footprints)
{
    std::vector<PcbLibWriteReport> out;
    QDir directory(dir);
    if (!directory.exists() && !QDir().mkpath(dir)) {
        PcbLibWriteReport report;
        report.path = dir;
        report.error = QStringLiteral("cannot create the folder %1").arg(dir);
        out.push_back(report);
        return out;
    }
    for (const PcbLibFootprint& fp : footprints) {
        const QString file = directory.filePath(fp.name + QStringLiteral(".PcbLib"));
        out.push_back(writePcbLibFile(file, std::vector<PcbLibFootprint>{fp}));
    }
    return out;
}

// ------------------------------------------------------------ inverse bridge
namespace {

QString extraString(const Entity& e, const char* key)
{
    const QJsonValue v = e.extra().value(QLatin1String(key));
    return v.isString() ? v.toString() : QString();
}

int extraInt(const Entity& e, const char* key, int fallback)
{
    const QJsonValue v = e.extra().value(QLatin1String(key));
    return v.isDouble() ? v.toInt() : fallback;
}

double degOf(double radians)
{
    double d = radians * 180.0 / M_PI;
    while (d < 0.0)
        d += 360.0;
    while (d >= 360.0)
        d -= 360.0;
    return d;
}

// The circle through three points (the perpendicular-bisector solution).
bool circleThrough(const Vec2d& a, const Vec2d& b, const Vec2d& c, Vec2d& centre, double& radius)
{
    const double d = 2.0 * (a.x * (b.y - c.y) + b.x * (c.y - a.y) + c.x * (a.y - b.y));
    if (std::abs(d) < 1e-12)
        return false;
    const double a2 = a.x * a.x + a.y * a.y;
    const double b2 = b.x * b.x + b.y * b.y;
    const double c2 = c.x * c.x + c.y * c.y;
    centre.x = (a2 * (b.y - c.y) + b2 * (c.y - a.y) + c2 * (a.y - b.y)) / d;
    centre.y = (a2 * (c.x - b.x) + b2 * (a.x - c.x) + c2 * (b.x - a.x)) / d;
    radius = (a - centre).length();
    return std::isfinite(radius) && radius > 0.0;
}

double sweepCcw(double fromDeg, double toDeg)
{
    double s = toDeg - fromDeg;
    if (s <= 0.0)
        s += 360.0;
    return s;
}

} // namespace

PcbLibBlockExport pcbLibFootprintFromBlock(const BlockDef& block)
{
    PcbLibBlockExport res;
    PcbLibFootprint fp;
    fp.name = block.name.trimmed();
    if (fp.name.isEmpty()) {
        res.error = QStringLiteral("the block states no name");
        return res;
    }
    // The library's anchor IS the origin: a block's primitives live in its own
    // frame, so the base point is taken out of the numbers here rather than
    // stated in a file that has no field for it.
    const Vec2d base = block.basePoint;
    if (base.x != 0.0 || base.y != 0.0)
        res.notes << QStringLiteral("the block's base point (%1,%2) was subtracted: a library "
                                    "states every primitive from its origin")
                         .arg(base.x, 0, 'f', 4)
                         .arg(base.y, 0, 'f', 4);

    int unnumbered = 0;
    int unknownRole = 0;
    int splitTracks = 0;
    int bulged = 0;
    int platedPads = 0;
    int drilledPads = 0;
    int barePads = 0;

    for (const auto& up : block.entities) {
        const Entity& e = *up;
        const QString role = extraString(e, "pcb.role");
        const int layer = extraInt(e, "pcb.layer", 0);

        if (role == QLatin1String("pad")) {
            pcb::PadFrame frame;
            if (!pcb::padFrame(e, frame)) {
                res.error = QStringLiteral("footprint '%1': a pad draws an outline this writer "
                                           "does not know (a pad is a 4-, 8- or 34-vertex "
                                           "polyline or a circle)").arg(fp.name);
                return res;
            }
            PcbLibPad p;
            p.designator = extraString(e, "pcb.pad");
            if (p.designator.isEmpty()) {
                ++unnumbered;
                continue;
            }
            p.position = frame.centre - base;
            p.topSize = p.midSize = p.botSize = Vec2d{frame.size.w, frame.size.h};
            p.shape = altiumShapeCode(frame.shape);
            p.rotationDeg = frame.rotation * 180.0 / M_PI;
            p.layer = frame.altiumLayer > 0 ? frame.altiumLayer : layer;
            // THE DRILL (card LIB-6). The block carries a pad's drill as
            // `pcb.hole` when its source stated one; writing it back is what
            // keeps a through-hole footprint from being exported as a surface
            // one. A block that states no drill exports hole 0, as before.
            p.holeSize = e.extra().value(QLatin1String(pcb::kPadHoleKey)).toDouble();
            // THE PLATED FLAG (card LIB-9). The block carries it as `pcb.plated`
            // ("1"/"0"); an ABSENT tag means plated, so a library written before
            // this card exports exactly as it did. A bare hole (a mounting hole
            // with no copper ring) that was imported from Altium or from KiCad's
            // `np_thru_hole` is written back with its flag, not as a plated pad
            // whose copper the reader would then find missing.
            p.plated = pcb::padPlatedFromTag(e.extra().value(QLatin1String(pcb::kPadPlatedKey)),
                                             true);
            if (p.holeSize > 0.0) {
                ++drilledPads;
                if (!p.plated)
                    ++barePads;
            } else {
                ++platedPads;
            }
            fp.pads.push_back(p);
            continue;
        }

        const PolylineEntity* poly = dynamic_cast<const PolylineEntity*>(&e);
        const TextEntity* text = dynamic_cast<const TextEntity*>(&e);

        if (poly) {
            for (const PolyVertex& v : poly->vertices())
                if (std::abs(v.bulge) > 1e-12)
                    ++bulged;
        }

        if (role == QLatin1String("track") && poly) {
            const auto& verts = poly->vertices();
            if (verts.size() < 2) {
                ++unknownRole;
                continue;
            }
            const size_t segments = poly->isClosed() ? verts.size() : verts.size() - 1;
            for (size_t i = 0; i < segments; ++i) {
                PcbLibTrack t;
                t.start = verts[i].pos - base;
                t.end = verts[(i + 1) % verts.size()].pos - base;
                t.width = poly->width();
                t.layer = layer;
                fp.tracks.push_back(t);
            }
            if (segments > 1)
                splitTracks += 1;
            continue;
        }

        if (role == QLatin1String("arc") && poly) {
            // The forward bridge draws an arc as its 16-segment polyline
            // (io/altium/PcbLibBlock.cpp): the inverse fits the circle back
            // through the first, middle and last sample.
            const auto& verts = poly->vertices();
            if (verts.size() < 3) {
                ++unknownRole;
                continue;
            }
            const Vec2d first = verts.front().pos - base;
            const Vec2d last = verts.back().pos - base;
            PcbLibArc a;
            a.width = poly->width();
            a.layer = layer;
            if ((first - last).length() < kGeomTol) {
                // A closed sample: the full circle the reader states as 0..360.
                // Three well-spread samples give the circle exactly; the MEAN of
                // the samples would not (the duplicated endpoint pulls it off
                // centre by r/N, which the digest would see).
                const Vec2d q0 = verts[0].pos - base;
                const Vec2d q1 = verts[verts.size() / 3].pos - base;
                const Vec2d q2 = verts[(2 * verts.size()) / 3].pos - base;
                Vec2d centre;
                double radius = 0.0;
                if (!circleThrough(q0, q1, q2, centre, radius)) {
                    res.error = QStringLiteral("footprint '%1': a full-circle arc's polyline is "
                                               "degenerate — no circle can be recovered from it")
                                    .arg(fp.name);
                    return res;
                }
                a.center = centre;
                a.radius = radius;
                a.startDeg = 0.0;
                a.endDeg = 360.0;
            } else {
                const Vec2d mid = verts[verts.size() / 2].pos - base;
                Vec2d centre;
                double radius = 0.0;
                if (!circleThrough(first, mid, last, centre, radius)) {
                    res.error = QStringLiteral("footprint '%1': an arc's polyline is collinear — "
                                               "no circle can be recovered from it").arg(fp.name);
                    return res;
                }
                a.center = centre;
                a.radius = radius;
                const double a0 = degOf((first - centre).angle());
                const double a1 = degOf((mid - centre).angle());
                const double a2 = degOf((last - centre).angle());
                if (sweepCcw(a0, a1) <= sweepCcw(a0, a2)) {
                    a.startDeg = a0;
                    a.endDeg = a0 + sweepCcw(a0, a2);
                } else {
                    a.startDeg = a2;
                    a.endDeg = a2 + sweepCcw(a2, a0);
                }
            }
            res.notes << QStringLiteral("an arc was recovered from its %1-segment polyline (the "
                                        "block's own approximation)").arg(int(verts.size()) - 1);
            fp.arcs.push_back(a);
            continue;
        }

        if (role == QLatin1String("fill") && poly) {
            const auto& verts = poly->vertices();
            if (verts.size() != 4) {
                ++unknownRole;
                continue;
            }
            const Vec2d p0 = verts[0].pos - base;
            const Vec2d p1 = verts[1].pos - base;
            const Vec2d p2 = verts[2].pos - base;
            const Vec2d p3 = verts[3].pos - base;
            const Vec2d mid = (p0 + p2) / 2.0;
            const double hx = (p1 - p0).length() / 2.0;
            const double hy = (p3 - p0).length() / 2.0;
            PcbLibFill f;
            f.corner1 = Vec2d{mid.x - hx, mid.y - hy};
            f.corner2 = Vec2d{mid.x + hx, mid.y + hy};
            f.rotationDeg = degOf((p1 - p0).angle());
            f.layer = layer;
            fp.fills.push_back(f);
            continue;
        }

        if (role == QLatin1String("region") && poly) {
            const auto& verts = poly->vertices();
            if (verts.size() < 3) {
                ++unknownRole;
                continue;
            }
            PcbLibRegion r;
            for (const auto& v : verts)
                r.outline.push_back(v.pos - base);
            r.layer = layer;
            fp.regions.push_back(r);
            continue;
        }

        if (role == QLatin1String("text") && text) {
            if (text->text().isEmpty() || !(text->height() > 0.0)) {
                // The reader drops a text with no string or no height, so
                // carrying it would not survive the round trip.
                res.notes << QStringLiteral("a text with no string or no height was skipped");
                continue;
            }
            PcbLibText t;
            t.text = text->text();
            t.position = text->position() - base;
            t.height = text->height();
            t.rotationDeg = degOf(text->rotation());
            t.layer = layer;
            fp.texts.push_back(t);
            continue;
        }

        ++unknownRole;
    }

    if (bulged > 0) {
        res.error = QStringLiteral("footprint '%1': %2 segment(s) carry a bulge (an arc segment), "
                                   "which a library track cannot state — refused rather than "
                                   "straightened").arg(fp.name).arg(bulged);
        return res;
    }

    pcb::FootprintEntry meta;
    QString metaError;
    if (pcb::footprintMeta(block.meta, meta, &metaError)) {
        fp.heightMm = meta.heightMm;
        fp.description = meta.description;
        // THE 3D REFERENCE back out (card LIB-5): a .PcbLib states the model as
        // a NAME (there is no path field) plus the placement fields, so the
        // native path is reduced to its file name here — named in a note, never
        // silently. The BODY's bytes are not in the .vkd (a reference is not a
        // file), so the written record states EMBED=FALSE: the model travels
        // beside the library, which is what a non-embedded Altium model is.
        if (meta.model.stated()) {
            PcbLibModel m;
            m.name = QFileInfo(meta.model.path).fileName();
            m.id = meta.model.id;
            m.embedded = false;
            m.checksum = meta.model.checksum;
            m.offset2d = Vec2d{meta.model.offsetX, meta.model.offsetY};
            m.rotation2d = meta.model.rotate2d;
            m.rotX = meta.model.rotateX;
            m.rotY = meta.model.rotateY;
            m.rotZ = meta.model.rotateZ;
            m.dz = meta.model.offsetZ;
            m.modelType = meta.model.modelType;
            fp.models.push_back(m);
            res.notes << QStringLiteral("the 3D model is written as the REFERENCE '%1' with "
                                        "EMBED=FALSE: a .PcbLib states a name, not a path, and "
                                        "the body's bytes live beside the library, not in the "
                                        "block")
                             .arg(m.name);
        }
    } else {
        res.notes << QStringLiteral("the block states no footprint metadata (%1): the height is "
                                    "written 0 and the description empty").arg(metaError);
    }
    fp.statedPattern = fp.name;

    if (unnumbered > 0)
        res.notes << QStringLiteral("%1 pad(s) with no designator were not carried: the reader "
                                    "would name them '(unnumbered)'").arg(unnumbered);
    if (unknownRole > 0)
        res.notes << QStringLiteral("%1 entity/ies this writer does not carry were skipped")
                         .arg(unknownRole);
    if (splitTracks > 0)
        res.notes << QStringLiteral("%1 polyline(s) of more than two vertices were written as one "
                                    "track per segment").arg(splitTracks);
    if (platedPads > 0)
        res.notes << QStringLiteral("%1 pad(s) are written plated with no hole (the library's flag "
                                    "for a surface pad; the block states no drill for them)")
                         .arg(platedPads);
    if (drilledPads > 0)
        res.notes << QStringLiteral("%1 pad(s) are written with the drill their block states "
                                    "(%2)").arg(drilledPads).arg(QLatin1String(pcb::kPadHoleKey));
    if (barePads > 0)
        res.notes << QStringLiteral("%1 drilled pad(s) are written NON-PLATED (%2 = \"0\"): a bare "
                                    "hole, with no copper ring to draw")
                         .arg(barePads).arg(QLatin1String(pcb::kPadPlatedKey));

    if (fp.pads.empty() && fp.tracks.empty() && fp.arcs.empty() && fp.fills.empty()
        && fp.regions.empty() && fp.texts.empty()) {
        res.error = QStringLiteral("footprint '%1' states nothing a library could carry: no pad, no "
                                   "contour, no text").arg(fp.name);
        return res;
    }

    res.footprint = std::move(fp);
    res.ok = true;
    return res;
}

} // namespace viki
